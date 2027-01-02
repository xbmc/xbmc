/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugRenderer.h"

#include "DebugFrameTime.h"
#include "OverlayRendererUtil.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayLibass.h"
#include "cores/VideoPlayer/DVDSubtitles/DVDSubtitlesLibass.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "rendering/RenderSystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "settings/SubtitlesSettings.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <ass/ass.h>

using namespace OVERLAY;

namespace
{
//! A graphic with a plot is at least this wide for its text, for a 1080 pixel high screen
constexpr float MIN_PLOT_WIDTH = 210.0f;
//! And at most this share of the screen
constexpr float MAX_GRAPHICS_WIDTH = 1.0f / 3.0f;
//! For this long after missed refreshes, the VSync line stays
constexpr auto MISSED_TIME = std::chrono::seconds(10);
//! After opening, until every graphic had the time for its first measurement
constexpr auto GRAPHICS_START_TIME = std::chrono::seconds(3);
//! Its value in the playerdebug.lines options
constexpr unsigned int VERDICT_LINE = 17;
//! In front of the lines at the other edge than the text position, by that position
constexpr std::array<std::string_view, 4> OTHER_EDGE = {"{\\an1}", "{\\an3}", "{\\an7}", "{\\an9}"};

struct TextRows
{
  int first;
  int last; //!< the row after the lowest one
};

//! How far down the text at the top goes and where the text at the bottom starts, 0 and -1 without
//! atTop, atBottom: whether there is text at that edge. How far it goes doesn't tell, as many lines
//! at the top reach beyond the middle.
std::pair<int, int> GetTextExtents(std::vector<TextRows> images, bool atTop, bool atBottom)
{
  if (images.empty())
    return {0, -1};
  std::ranges::sort(images, {}, &TextRows::first);
  const int first = images.front().first;
  const int last = std::ranges::max_element(images, {}, &TextRows::last)->last;
  if (!atBottom)
    return {last, -1};
  if (!atTop)
    return {0, first};

  // The space between both is larger than that between two lines
  int covered = images.front().last;
  int gap = 0;
  std::pair<int, int> extents{last, -1};
  for (const TextRows& image : images)
  {
    if (image.first - covered > gap)
    {
      gap = image.first - covered;
      extents = {covered, image.first};
    }
    covered = std::max(covered, image.last);
  }
  return extents;
}
} // namespace

//! What libass laid out, prepared so it stays valid after libass lays out the next text
struct CDebugRenderer::TextImages
{
#if defined(HAS_GLES)
  //! Packed into textures with their quads, so the render thread only uploads them
  std::vector<OVERLAY::SQuads> pages;
  bool Empty() const { return pages.empty(); }
#else
  std::vector<ASS_Image> images; //!< linked through next, once complete
  std::vector<unsigned char> bitmapPool;
  bool Empty() const { return images.empty(); }
  ASS_Image* First() { return images.empty() ? nullptr : images.data(); }
#endif
  KODI::SUBTITLES::STYLE::renderOpts opts{};
  // In the frame it was laid out for
  int bottom{0}; //!< the lowest row of the text at the top, 0 without
  int lowerTop{-1}; //!< the highest row of the text at the bottom, -1 without
  std::vector<CRect> rects; //!< of its pieces
  bool changed{false}; //!< whether libass reported a change since the last layout handed over
  std::chrono::nanoseconds time{0};
};

class CDebugRenderer::CTextLayout : private CThread
{
public:
  CTextLayout() : CThread("DebugText") {}
  ~CTextLayout() override { StopThread(true); }

  //! Lay out the text for these options. A request that has not started yet is replaced.
  void Request(std::shared_ptr<CSubtitlesAdapter> adapter,
               std::vector<std::string> lines,
               std::shared_ptr<CDVDSubtitlesLibass> libass,
               double pts,
               const KODI::SUBTITLES::STYLE::renderOpts& opts,
               std::shared_ptr<KODI::SUBTITLES::STYLE::style> style,
               int maxTextureSize)
  {
    const bool textAtBottom = style->alignment == KODI::SUBTITLES::STYLE::FontAlign::SUB_LEFT ||
                              style->alignment == KODI::SUBTITLES::STYLE::FontAlign::SUB_RIGHT;
    bool atTop = false;
    bool atBottom = false;
    for (const std::string& line : lines)
    {
      const bool other = std::ranges::any_of(OTHER_EDGE, [&line](std::string_view prefix)
                                             { return line.starts_with(prefix); });
      // A line without text leaves no images
      if (line.size() > (other ? OTHER_EDGE[0].size() : 0))
        (textAtBottom != other ? atBottom : atTop) = true;
    }
    {
      std::unique_lock lock(m_section);
      m_request = Job{std::move(adapter), std::move(lines), std::move(libass), pts,   opts,
                      std::move(style),   maxTextureSize,   m_generation,      atTop, atBottom};
    }
    if (!IsRunning())
      Create();
    m_requested.Set();
  }

  //! The newest finished layout, if there is one that was not taken yet
  std::unique_ptr<TextImages> Take()
  {
    std::unique_lock lock(m_section);
    return std::move(m_result);
  }

  //! Forget the requested text and drop a layout still running for it
  void Cancel()
  {
    std::unique_lock lock(m_section);
    m_request.reset();
    m_result.reset();
    ++m_generation;
  }

private:
  struct Job
  {
    std::shared_ptr<CSubtitlesAdapter> adapter;
    std::vector<std::string> lines;
    std::shared_ptr<CDVDSubtitlesLibass> libass;
    double pts;
    KODI::SUBTITLES::STYLE::renderOpts opts;
    std::shared_ptr<KODI::SUBTITLES::STYLE::style> style;
    int maxTextureSize;
    unsigned int generation;
    bool atTop{false}; //!< whether there is text at the top edge
    bool atBottom{false};
  };

  void Process() override
  {
    while (!m_bStop)
    {
      if (AbortableWait(m_requested) != WAIT_SIGNALED)
        break;

      std::optional<Job> job;
      {
        std::unique_lock lock(m_section);
        job.swap(m_request);
      }
      if (!job)
        continue;

      const auto start = std::chrono::steady_clock::now();
      if (job->adapter)
      {
        // Flush and add subtitles on this thread so the render thread never contends with
        // RenderImage() on libass's lock or leaves a half-populated set of lines.
        // FIXME: We currently force ASS_Event's and the current PTS of rendering with fixed
        // values to allow perpetual display of on-screen text.
        job->adapter->FlushSubtitles();
        for (std::string& line : job->lines)
          job->adapter->AddSubtitle(line, 0., 5000000.);
      }
      int changes = 0;
      // Only this thread lays out the debug text, so the images stay valid until they are prepared
      ASS_Image* images = job->libass->RenderImage(job->pts, job->opts, job->style, &changes);
      auto result = std::make_unique<TextImages>();
      std::vector<TextRows> rows;
      for (const ASS_Image* image = images; image; image = image->next)
      {
        if ((image->color & 0xFF) != 0xFF && image->w > 0 && image->h > 0)
        {
          rows.push_back({image->dst_y, image->dst_y + image->h});
          result->rects.emplace_back(
              CPoint(static_cast<float>(image->dst_x), static_cast<float>(image->dst_y)),
              CSize(static_cast<float>(image->w), static_cast<float>(image->h)));
        }
      }
      std::tie(result->bottom, result->lowerTop) =
          GetTextExtents(std::move(rows), job->atTop, job->atBottom);
#if defined(HAS_GLES)
      if (!OVERLAY::convert_quad_pages(images, result->pages, job->maxTextureSize))
        result->pages.clear();
#else
      size_t imageCount = 0;
      size_t totalBytes = 0;
      for (const ASS_Image* image = images; image; image = image->next)
      {
        // Invisible images are skipped when the overlay is created anyway
        if ((image->color & 0xFF) == 0xFF || image->w <= 0 || image->h <= 0)
          continue;
        ++imageCount;
        totalBytes += static_cast<size_t>(image->w) * static_cast<size_t>(image->h);
      }
      result->images.reserve(imageCount);
      result->bitmapPool.resize(totalBytes);
      size_t offset = 0;
      for (const ASS_Image* image = images; image; image = image->next)
      {
        if ((image->color & 0xFF) == 0xFF || image->w <= 0 || image->h <= 0)
          continue;
        unsigned char* dst = result->bitmapPool.data() + offset;
        for (int y = 0; y < image->h; ++y)
          std::memcpy(dst + static_cast<size_t>(y) * image->w,
                      image->bitmap + static_cast<size_t>(y) * image->stride, image->w);
        ASS_Image& copy = result->images.emplace_back(*image);
        copy.bitmap = dst;
        copy.stride = image->w;
        offset += static_cast<size_t>(image->w) * static_cast<size_t>(image->h);
      }
      for (size_t i = 0; i < result->images.size(); ++i)
        result->images[i].next = i + 1 < result->images.size() ? &result->images[i + 1] : nullptr;
#endif
      result->opts = job->opts;
      result->changed = changes > 0;
      result->time = std::chrono::steady_clock::now() - start;

      std::unique_lock lock(m_section);
      if (job->generation != m_generation)
        continue;
      // A layout that was not taken yet may have changed the text, which this one then only repeats
      if (m_result)
        result->changed = result->changed || m_result->changed;
      m_result = std::move(result);
    }
  }

  CCriticalSection m_section;
  CEvent m_requested;
  std::optional<Job> m_request;
  std::unique_ptr<TextImages> m_result;
  unsigned int m_generation{0};
};

CDebugRenderer::CDebugRenderer()
{
}

CDebugRenderer::~CDebugRenderer()
{
  Dispose();
}

void CDebugRenderer::Initialize()
{
  if (m_isInitialized)
    return;

  m_adapter = std::make_shared<CSubtitlesAdapter>();

  m_isInitialized = m_adapter->Initialize();
  if (!m_isInitialized)
  {
    CLog::Log(LOGERROR, "{} - Failed to configure OSD info debug renderer", __FUNCTION__);
    m_adapter.reset();
    return;
  }

  m_opened = std::chrono::steady_clock::now();
  m_textPosition = std::clamp(
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoDebugTextPosition, 0,
      3);
  m_overlayRenderer.SetTextPosition(m_textPosition);

  // We create only a single overlay with a fixed PTS for each rendered frame
  m_overlay = m_adapter->CreateOverlay();
  m_overlayRenderer.AddOverlay(m_overlay, 1000000., 0);

  // Kick the dirty-driven walk skip so the toggle takes effect this frame;
  // without this the walk stays idle and the debug overlay never starts
  // rendering until something else dirties the GUI.
  OVERLAY::MarkDirty();
}

void CDebugRenderer::Dispose()
{
  if (!m_isInitialized)
    return;

  m_isInitialized = false;
  m_frameGraph.Reset();
  m_coreUsage.Reset();
  m_systemInfo.Reset();
  m_verdict.Reset();
  m_syncGraph.Reset();
  m_networkGraph.Reset();
  m_bufferGraph.Reset();
  m_pictureGraph.Reset();
  m_threadGraph.Reset();
  m_overlayRenderer.Flush();
  m_overlayRenderer.ResetStyle();
  m_overlayRenderer.ResetText();
  m_overlay.reset();
  m_lines.clear();
  OVERLAY::MarkDirty();
  m_adapter.reset();
}

void CDebugRenderer::SetInfo(DEBUG_INFO_PLAYER& info, const DEBUG_INFO_FRAMES& frames)
{
  if (!m_isInitialized)
    return;

  m_showFrameGraph =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoDebugGraph;
  if (m_showFrameGraph)
    m_frameGraph.SetFrames(frames);

  // Every line in the order shown at the top, with its value in the playerdebug.lines options. Lines
  // that are switched off there are skipped below, and lines with nothing to show are left out.
  struct Line
  {
    std::string_view name;
    unsigned int option;
    std::string text;
  };
  std::vector<Line> lines = {
      {"audio", 0, info.audio},
      {"video", 1, info.video},
      {"player", 2, info.player},
      {"network", 16, info.network.empty() ? "" : "Network: " + info.network},
      {"framesizes", 3, {}},
      {"cores", 4, {}},
      {"system", 5, {}},
      {"frames", 6, {}},
      {"cadence", 13, info.cadence.empty() ? "" : "Cadence: " + info.cadence},
      {"decoder", 14, info.decoder.empty() ? "" : "Decoder: " + info.decoder},
      {"overlay", 10, {}},
      {"background", 11, {}},
      {"threads", 7, {}},
      {"vsync", 8, info.vsync},
      {"geometry", 9, info.contentGeometry},
      {"audiooutput", 18, info.audioOutput.empty() ? "" : "Audio out: " + info.audioOutput},
      {"hdr", 15, info.hdr.empty() ? "" : "HDR: " + info.hdr},
      {"renderer", 12, info.renderer},
      {"verdict", VERDICT_LINE, {}}};
  const auto set = [&lines](std::string_view name, std::string text)
  { std::ranges::find(lines, name, &Line::name)->text = std::move(text); };

  if (m_showFrameGraph)
    set("framesizes", m_frameGraph.GetLegend());

  const auto& advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  // While recording, everything is sampled for the recording, also what isn't shown
  m_coreGraph = static_cast<CDebugCoreUsage::Graph>(advancedSettings->m_videoDebugThreadsGraph);
  if (advancedSettings->m_videoDebugThreadsCores || m_coreGraph != CDebugCoreUsage::Graph::OFF ||
      m_recording)
    m_coreUsage.Update(m_coreGraph,
                       m_coreGraph != CDebugCoreUsage::Graph::OFF &&
                           advancedSettings->m_videoDebugCpuGraphMemory,
                       m_systemInfo.GetLateFrames(), m_systemInfo.GetThermalStatus());
  if (advancedSettings->m_videoDebugThreadsCores)
  {
    const std::string coreUsage = m_coreUsage.GetSummary();
    if (!coreUsage.empty())
      set("cores", "Cores: " + coreUsage);
  }

  m_systemGraph = advancedSettings->m_videoDebugSystemGraph;
  m_showSyncGraph = advancedSettings->m_videoDebugSyncGraph;
  if (m_showSyncGraph)
    m_syncGraph.Update(info.audioSync, info.vsyncState);
  m_showNetworkGraph = advancedSettings->m_videoDebugNetworkGraph;
  if (m_showNetworkGraph)
    m_networkGraph.Update(info.networkState, info.cacheLevel, info.cacheBytes,
                          advancedSettings->m_videoDebugBufferGraph && m_buffersVisible);
  m_showBufferGraph = advancedSettings->m_videoDebugBufferGraph;
  if (m_showBufferGraph)
    m_bufferGraph.Update(info, advancedSettings->m_videoDebugPictureGraph && m_picturesVisible &&
                                   std::abs(info.cadenceState.fps -
                                            static_cast<float>(info.decoderState.fps)) < 0.001f);
  m_showPictureGraph = advancedSettings->m_videoDebugPictureGraph;
  if (m_showPictureGraph)
    m_pictureGraph.Update(info.cadenceState, info.pictures);
  m_showThreadGraph = advancedSettings->m_videoDebugThreadGraph;
  m_alarm = advancedSettings->m_videoDebugAlarm;
  const bool judge = m_recording || advancedSettings->m_videoDebugHighlight ||
                     advancedSettings->m_videoDebugHideLines || m_alarm ||
                     (advancedSettings->m_videoDebugLines & (1u << VERDICT_LINE));
  const bool timeFrames = advancedSettings->m_videoDebugFrames || m_systemGraph || judge ||
                          m_coreGraph == CDebugCoreUsage::Graph::HISTORY;
  // The Overlay and Background lines are summed up once a second there too
  constexpr unsigned int OVERLAY_LINES = (1u << 10) | (1u << 11);
  if (advancedSettings->m_videoDebugSystem || timeFrames ||
      (advancedSettings->m_videoDebugLines & OVERLAY_LINES))
    m_systemInfo.Update(timeFrames);
  if (judge)
  {
    m_verdict.Update({info.networkState, info.cadenceState, info.decoderState, info.audioSync,
                      m_systemInfo.GetLateFrames(), m_systemInfo.GetThermalStatus(),
                      m_systemInfo.GetFreeMemory(), m_systemInfo.GetTotalMemory(), info.playback});
    if (const std::string verdict = m_verdict.GetSummary(); !verdict.empty())
      set("verdict", "Verdict: " + verdict);
  }
  if (advancedSettings->m_videoDebugSystem)
  {
    const std::string systemInfo = m_systemInfo.GetSystemSummary();
    if (!systemInfo.empty())
      set("system", "System: " + systemInfo);
  }
  if (advancedSettings->m_videoDebugFrames)
  {
    const std::string frameInfo = m_systemInfo.GetFrameSummary();
    if (!frameInfo.empty())
      set("frames", "Frames: " + frameInfo);
  }
  if (const std::string overlayInfo = m_systemInfo.GetOverlaySummary(); !overlayInfo.empty())
    set("overlay", "Overlay: " + overlayInfo);
  if (const std::string background = m_systemInfo.GetBackgroundSummary(); !background.empty())
    set("background", "Background: " + background);

  if (advancedSettings->m_videoDebugThreads || m_showThreadGraph)
  {
    const std::string threadUsage =
        m_threadUsage.GetSummary(advancedSettings->m_videoDebugThreadsCount);
    if (!threadUsage.empty())
      set("threads", "Threads: " + threadUsage);
  }
  if (m_showThreadGraph)
    m_threadGraph.Update(m_threadUsage.GetEntries(), advancedSettings->m_videoDebugThreadsCount);

  if (m_recording)
  {
    m_recordValues = {"cores=" + m_coreUsage.GetSummary(),
                      "system=" + m_systemInfo.GetSystemSummary(),
                      "frames=" + m_systemInfo.GetFrameSummary(),
                      "overlay=" + m_systemInfo.GetOverlaySummary(),
                      "background=" + m_systemInfo.GetBackgroundSummary(),
                      "threads=" + m_threadUsage.GetSummary(10),
                      "cadence=" + info.cadence,
                      "decoder=" + info.decoder,
                      "hdr=" + info.hdr,
                      "network=" + info.network,
                      "audioout=" + info.audioOutput,
                      "verdict=" + m_verdict.GetSummary()};
    for (std::string& value : m_recordValues)
    {
      value = StripAss(value);
      // A row per second, so lines that are several on screen stay in one
      StringUtils::Replace(value, "\n", " | ");
    }
  }

  // After the recording's values, which have no colours
  if (advancedSettings->m_videoDebugHighlight)
  {
    // Severe problems come first, so a line with several gets the worst one's colour
    std::vector<std::string_view> highlighted;
    for (const CDebugVerdict::Problem& problem : m_verdict.GetProblems())
    {
      const std::string_view name = CDebugVerdict::GetLine(problem.kind);
      const auto line = std::ranges::find(lines, name, &Line::name);
      if (line == lines.end() || std::ranges::find(highlighted, name) != highlighted.end())
        continue;
      line->text = CDebugVerdict::Highlight(line->text, problem.severe);
      highlighted.push_back(name);
    }
  }

  // What a graphic shows needs no line, unless the line is about a problem. A graphic can also be
  // missing, e.g. without room for it, but not yet right after the overlay opened.
  const auto now = std::chrono::steady_clock::now();
  const bool opening = now - m_opened < GRAPHICS_START_TIME;
  if (info.vsyncState.missed > m_missedRefreshes)
    m_lastMissed = now;
  m_missedRefreshes = info.vsyncState.missed;
  const auto isProblem = [this](const Line& line)
  {
    return std::ranges::any_of(m_verdict.GetProblems(),
                               [&line](const CDebugVerdict::Problem& problem)
                               { return CDebugVerdict::GetLine(problem.kind) == line.name; });
  };
  const auto hidden = [&](const Line& line)
  {
    // Shown at first in the alarm mode, too, so it doesn't look as if nothing was opened
    if (m_alarm)
      return line.name == "verdict" ? m_verdict.GetProblems().empty() && !opening
                                    : !isProblem(line);
    if (line.name == "verdict")
      return advancedSettings->m_videoDebugVerdictProblems && m_verdict.GetProblems().empty();

    const auto shown = [&](bool enabled, bool visible) { return enabled && (visible || opening); };
    const bool buffers = shown(m_showBufferGraph, m_buffersVisible);
    const bool cpuGraph = shown(m_coreGraph != CDebugCoreUsage::Graph::OFF, m_coresVisible);
    // The bars don't show the temperature
    const bool heatShown =
        m_coreGraph == CDebugCoreUsage::Graph::HISTORY || m_systemInfo.GetThermalStatus() <= 0;
    if (!advancedSettings->m_videoDebugHideLines ||
        !((line.name == "cores" && cpuGraph) ||
          (line.name == "system" && cpuGraph && advancedSettings->m_videoDebugCpuGraphMemory &&
           heatShown) ||
          (line.name == "frames" && shown(m_systemGraph, m_framesVisible)) ||
          (line.name == "network" && shown(m_showNetworkGraph, m_networkVisible)) ||
          (line.name == "vsync" && shown(m_showSyncGraph, m_syncVisible) &&
           now - m_lastMissed > MISSED_TIME) ||
          // The corrections are in the A/V sync graphic
          (line.name == "audio" && buffers && shown(m_showSyncGraph, m_syncVisible)) ||
          ((line.name == "video" || line.name == "player") && buffers) ||
          (line.name == "cadence" && shown(m_showPictureGraph, m_picturesVisible)) ||
          (line.name == "threads" && shown(m_showThreadGraph, m_threadsVisible))))
      return false;
    return !isProblem(line);
  };

  // The lines chosen for the other edge go there on the same side, each with an alignment of its
  // own, which libass stacks apart from the others
  const bool bottom = m_textPosition >= 2;
  std::vector<Line*> shown;
  std::vector<Line*> other;
  std::vector<CDebugSelfCheck::Line> checked;
  for (Line& line : lines)
  {
    const bool selected = (advancedSettings->m_videoDebugLines & (1u << line.option)) ||
                          (m_alarm && line.option == VERDICT_LINE);
    if (!selected)
      continue;
    const bool hide = hidden(line);
    if (m_recording && !line.text.empty())
      checked.push_back(
          {line.name, !hide,
           line.name == "verdict" ? !m_verdict.GetProblems().empty() : isProblem(line)});
    if (hide)
      continue;
    if (advancedSettings->m_videoDebugBottomLines & (1u << line.option))
      other.push_back(&line);
    else
      shown.push_back(&line);
  }
  std::vector<std::string> text;
  // Libass stacks bottom aligned lines upwards, so they are added last to first to keep the order.
  // A line can hold several, separated by newlines.
  const auto add = [&text](std::vector<Line*>& group, bool upwards, std::string_view prefix)
  {
    if (upwards)
    {
      std::ranges::reverse(group);
      // At the bottom, these are the lowest: Verdict, Audio, Audio output, HDR
      static constexpr std::array<unsigned int, 4> LOWEST = {VERDICT_LINE, 0, 18, 15};
      std::ranges::stable_sort(
          group, {}, [](const Line* line)
          { return std::ranges::find(LOWEST, line->option) - LOWEST.begin(); });
    }
    for (Line* line : group)
    {
      std::vector<std::string> parts = StringUtils::Split(line->text, '\n');
      if (parts.empty())
        parts.emplace_back();
      if (upwards)
        std::ranges::reverse(parts);
      for (std::string& part : parts)
      {
        // Trailing spaces, e.g. after the VSync values, would get a box of their own with a text
        // background
        StringUtils::TrimRight(part);
        if (!part.empty())
          text.emplace_back(std::string(prefix) + part);
      }
    }
  };
  add(shown, bottom, "");
  add(other, !bottom, OTHER_EDGE[m_textPosition]);
  SetLines(std::move(text));
  SetCheckedLines(std::move(checked), now - m_lastMissed <= MISSED_TIME);
}

void CDebugRenderer::SetCheckedLines(std::vector<CDebugSelfCheck::Line> lines, bool missedRefreshes)
{
  if (!m_recording)
    return;
  const auto& advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  auto& graphs = m_checkInput.graphs;
  graphs[CDebugSelfCheck::CORES].enabled = m_coreGraph != CDebugCoreUsage::Graph::OFF;
  graphs[CDebugSelfCheck::FRAMES].enabled = m_systemGraph;
  graphs[CDebugSelfCheck::SYNC].enabled = m_showSyncGraph;
  graphs[CDebugSelfCheck::NETWORK].enabled = m_showNetworkGraph;
  graphs[CDebugSelfCheck::BUFFERS].enabled = m_showBufferGraph;
  graphs[CDebugSelfCheck::PICTURES].enabled = m_showPictureGraph;
  graphs[CDebugSelfCheck::THREADS].enabled = m_showThreadGraph;
  m_checkInput.lines = std::move(lines);
  m_checkInput.alarm = m_alarm;
  m_checkInput.hideLines = advancedSettings->m_videoDebugHideLines;
  m_checkInput.verdictProblems = advancedSettings->m_videoDebugVerdictProblems;
  m_checkInput.memoryInCpuGraph = advancedSettings->m_videoDebugCpuGraphMemory;
  m_checkInput.heatNotShown =
      m_coreGraph != CDebugCoreUsage::Graph::HISTORY && m_systemInfo.GetThermalStatus() > 0;
  m_checkInput.missedRefreshes = missedRefreshes;
  m_checkInput.secondsChosen = advancedSettings->m_videoDebugGraphicsMinutes * 60;
}

void CDebugRenderer::SetInfo(DEBUG_INFO_VIDEO& video, DEBUG_INFO_RENDER& render)
{
  if (!m_isInitialized)
    return;

  m_showFrameGraph = false;
  m_coreGraph = CDebugCoreUsage::Graph::OFF;
  m_systemGraph = false;
  m_showSyncGraph = false;
  m_showNetworkGraph = false;
  m_showBufferGraph = false;
  m_showPictureGraph = false;
  m_showThreadGraph = false;
  m_alarm = false;

  std::vector<std::string> lines = {video.videoSource, video.metaPrim, video.metaLight,
                                    video.shader,      video.render,   render.renderFlags,
                                    render.videoOutput};
  // Libass stacks bottom aligned lines upwards
  if (m_textPosition >= 2)
    std::ranges::reverse(lines);
  SetLines(std::move(lines));
}

void CDebugRenderer::SetLines(std::vector<std::string> lines)
{
  if (lines == m_lines)
    return;

  m_lines = std::move(lines);
  m_overlayRenderer.SetLines(m_adapter, m_lines);
}

void CDebugRenderer::FillRecord(KODI::DEBUG_FRAME_TIME::FrameRecord& record) const
{
  // 3D videos are rendered once per eye
  record.graph += m_graphTime;
  record.graphRects += m_graphRects;
  record.graphBytes += m_graphBytes;
  record.cpuGraphic += m_cpuTime;
  record.framesGraphic += m_framesTime;
  if (m_lastLayout)
    record.layout = *m_lastLayout;
}

CDebugSession::Second CDebugRenderer::GetRecordSecond()
{
  CDebugSession::Second second;
  second.lateFrames = m_systemInfo.GetLateFrames();
  second.slowestFrameMs = m_systemInfo.GetSlowestFrame();
  second.problems = m_verdict.GetProblems();

  // There are no graphics outside of the fullscreen video, and not all right after opening
  if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() &&
      std::chrono::steady_clock::now() - m_opened > 2 * GRAPHICS_START_TIME)
  {
    m_checkInput.text = m_overlayRenderer.TextRects();
    m_checkInput.threads.clear();
    if (const auto threads = m_threadUsage.GetEntries(); threads && m_showThreadGraph)
      std::ranges::transform(*threads, std::back_inserter(m_checkInput.threads),
                             &CDebugThreadUsage::Entry::name);
    CDebugSelfCheck::Result result = m_selfCheck.Check(m_checkInput);
    second.checked = true;
    second.failedChecks = std::move(result.failed);
    second.checkNotes = std::move(result.notes);
  }
  for (CDebugSelfCheck::GraphState& graph : m_checkInput.graphs)
    graph.drawn = false;
  return second;
}

std::string CDebugRenderer::StripAss(const std::string& text)
{
  std::string plain;
  plain.reserve(text.size());
  bool inTag = false;
  for (const char c : text)
  {
    if (c == '{')
      inTag = true;
    else if (c == '}')
      inTag = false;
    else if (!inTag)
      plain += c;
  }
  return plain;
}

CDebugRenderer::GraphicsLayout CDebugRenderer::PrepareGraphics(const CRect& view)
{
  const auto& advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const float size = static_cast<float>(advancedSettings->m_videoDebugGraphicsSize) / 100;
  // Corners as in the settings: bit 0 is the right side, bit 1 the bottom. If the text is in the
  // same corner, the graphics move to the other side. So they do for the lines at the other edge,
  // which are on the text's side.
  int corner = advancedSettings->m_videoDebugGraphicsPosition;
  const bool otherEdge =
      (advancedSettings->m_videoDebugLines & advancedSettings->m_videoDebugBottomLines) != 0;
  if (corner == m_textPosition || (otherEdge && corner == (m_textPosition ^ 2)))
    corner ^= 1;

  GraphicsLayout layout;
  layout.right = (corner & 1) != 0;
  layout.bottom = (corner & 2) != 0;
  float scale = std::max(view.Height() / 1080.0f, 0.5f) * size;
  // The seconds have a fixed width in pixels, so the time shown gives the graphics' width
  DebugTimeAxis axis;
  axis.pixels = std::max(1, advancedSettings->m_videoDebugGraphicsPixels);
  const int maxPlotWidth =
      static_cast<int>(view.Width() * MAX_GRAPHICS_WIDTH) - CDebugCanvas::Width(scale, {0, 0});
  axis.seconds = std::max(
      std::min(advancedSettings->m_videoDebugGraphicsMinutes * 60, maxPlotWidth / axis.pixels),
      static_cast<int>(MIN_PLOT_WIDTH * std::max(scale, 0.7f)) / axis.pixels);
  axis.seconds = std::clamp(axis.seconds, 1, static_cast<int>(DebugTimeAxis::MAX_SECONDS));
  m_checkInput.secondsShown = axis.seconds;
  m_checkInput.pixels = axis.pixels;
  if (m_coreGraph != CDebugCoreUsage::Graph::OFF)
  {
    const auto start = std::chrono::steady_clock::now();
    layout.cores = m_coreUsage.Prepare(view, m_coreGraph, scale, axis);
    m_cpuTime = std::chrono::steady_clock::now() - start;
    m_cpuDraw = m_coreUsage.DrawTime();
    m_cpuDrawCpu = m_coreUsage.DrawCpuTime();
    if (m_coreUsage.GetScale() > 0.0f)
      scale = m_coreUsage.GetScale();
  }
  // The others line up with the CPU graphic above them and share its margins
  layout.margin = CDebugCanvas::MARGIN * scale;
  if (m_systemGraph)
  {
    const float used = layout.cores.Height() > 0.0f ? layout.cores.Height() + layout.margin : 0.0f;
    const auto start = std::chrono::steady_clock::now();
    layout.frames = m_systemInfo.Prepare(scale, axis, view.Height() - used - 2 * layout.margin);
    m_framesTime = std::chrono::steady_clock::now() - start;
    m_framesDraw = m_systemInfo.DrawTime();
    m_framesDrawCpu = m_systemInfo.DrawCpuTime();
  }
  const auto prepare = [&](auto& graphic)
  {
    float used = 0.0f;
    for (const CSize& above : {layout.cores, layout.frames, layout.sync, layout.network,
                               layout.buffers, layout.pictures, layout.threads})
      used += above.Height() > 0.0f ? above.Height() + layout.margin : 0.0f;
    const auto start = std::chrono::steady_clock::now();
    const CSize shown = graphic.Prepare(scale, axis, view.Height() - used - 2 * layout.margin);
    // Counted with the frame time graphic
    m_framesTime += std::chrono::steady_clock::now() - start;
    return shown;
  };
  if (m_showSyncGraph)
    layout.sync = prepare(m_syncGraph);
  if (m_showNetworkGraph)
    layout.network = prepare(m_networkGraph);
  if (m_showBufferGraph)
    layout.buffers = prepare(m_bufferGraph);
  if (m_showPictureGraph)
    layout.pictures = prepare(m_pictureGraph);
  if (m_showThreadGraph)
    layout.threads = prepare(m_threadGraph);
  layout.redrawn = (layout.cores.Width() > 0.0f && m_coreUsage.Redrew()) ||
                   (layout.frames.Width() > 0.0f && m_systemInfo.Redrew()) ||
                   (layout.sync.Width() > 0.0f && m_syncGraph.Redrew()) ||
                   (layout.network.Width() > 0.0f && m_networkGraph.Redrew()) ||
                   (layout.buffers.Width() > 0.0f && m_bufferGraph.Redrew()) ||
                   (layout.pictures.Width() > 0.0f && m_pictureGraph.Redrew()) ||
                   (layout.threads.Width() > 0.0f && m_threadGraph.Redrew());
  m_coresVisible = layout.cores.Width() > 0.0f;
  m_framesVisible = layout.frames.Width() > 0.0f;
  m_syncVisible = layout.sync.Width() > 0.0f;
  m_networkVisible = layout.network.Width() > 0.0f;
  m_buffersVisible = layout.buffers.Width() > 0.0f;
  m_picturesVisible = layout.pictures.Width() > 0.0f;
  m_threadsVisible = layout.threads.Width() > 0.0f;
  return layout;
}

void CDebugRenderer::RenderGraphics(const CRect& view, const GraphicsLayout& layout)
{
  const float margin = layout.margin;
  float height = 0.0f;
  for (const CSize& graphic : {layout.cores, layout.frames, layout.sync, layout.network,
                               layout.buffers, layout.pictures, layout.threads})
    height += graphic.Height() > 0.0f ? graphic.Height() + margin : 0.0f;

  float y = layout.bottom ? view.y2 - height : view.y1 + margin;
  const auto render = [&](const auto& graphic, const CSize& size, CDebugSelfCheck::Graph id)
  {
    if (size.Width() <= 0.0f)
      return;
    const CPoint position(layout.right ? view.x2 - margin - size.Width() : view.x1 + margin, y);
    graphic.RenderAt(position);
    m_checkInput.graphs[id].rect = CRect(position - view.P1(), size);
    m_checkInput.graphs[id].drawn |= graphic.Redrew();
    y += size.Height() + margin;
  };
  render(m_coreUsage, layout.cores, CDebugSelfCheck::CORES);
  render(m_systemInfo, layout.frames, CDebugSelfCheck::FRAMES);
  render(m_syncGraph, layout.sync, CDebugSelfCheck::SYNC);
  render(m_networkGraph, layout.network, CDebugSelfCheck::NETWORK);
  render(m_bufferGraph, layout.buffers, CDebugSelfCheck::BUFFERS);
  render(m_pictureGraph, layout.pictures, CDebugSelfCheck::PICTURES);
  render(m_threadGraph, layout.threads, CDebugSelfCheck::THREADS);
}

void CDebugRenderer::Render(CRect& src, CRect& dst, CRect& view)
{
  if (!m_isInitialized)
    return;

  const auto graphicsStart = std::chrono::steady_clock::now();
  const auto graphicsCpuStart = KODI::DEBUG_FRAME_TIME::ThreadCpuTime();
  m_graphTime = m_cpuTime = m_framesTime = {};
  m_graphDraw = m_cpuDraw = m_framesDraw = {};
  m_graphDrawCpu = m_cpuDrawCpu = m_framesDrawCpu = {};
  m_graphRects = 0;
  m_graphBytes = 0;
  m_coresVisible = m_framesVisible = m_syncVisible = m_networkVisible = false;
  m_buffersVisible = m_picturesVisible = m_threadsVisible = false;
  for (CDebugSelfCheck::GraphState& graph : m_checkInput.graphs)
    graph.rect = {};
  // Counted from the view's top left corner, as the text is
  m_checkInput.screen = CRect(0.0f, 0.0f, view.Width(), view.Height());
  bool redrawn = false;
  if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() && !m_alarm)
  {
    // When the CPU or frame time graphic is drawn again in this frame, new packets in the frame
    // size graph wait for the next frame, so both don't add up to one slow frame. The frame size
    // graph is still rendered first, below the other graphics.
    const GraphicsLayout layout = PrepareGraphics(view);
    redrawn = layout.redrawn;
    if (m_showFrameGraph)
    {
      const auto start = std::chrono::steady_clock::now();
      m_frameGraph.SetTextExtents(m_overlayRenderer.TextBottom(), m_overlayRenderer.TextLowerTop());
      redrawn = m_frameGraph.Render(view, !layout.redrawn) || redrawn;
      m_graphTime = std::chrono::steady_clock::now() - start;
      m_graphDraw = m_frameGraph.DrawTime();
      m_graphDrawCpu = m_frameGraph.DrawCpuTime();
      m_graphRects = m_frameGraph.UploadedRects();
      m_graphBytes = m_frameGraph.UploadedBytes();
    }
    RenderGraphics(view, layout);
  }
  m_graphicsTime = std::chrono::steady_clock::now() - graphicsStart;
  m_graphicsCpu = KODI::DEBUG_FRAME_TIME::ThreadCpuTime() - graphicsCpuStart;
  m_overlayRenderer.SetGraphicsRedrawn(redrawn);

  m_overlayRenderer.SetVideoRect(src, dst, view);
  m_overlayRenderer.Render(0);
  m_lastLayout = m_overlayRenderer.TakeLayoutTime();
  if (m_lastLayout)
    m_systemInfo.AddTextLayoutTime(*m_lastLayout);

  // Sustain the dirty-driven Render skip while the debug OSD is enabled.
  // Unlike video subtitles (which call AddOverlay per video frame and so
  // mark dirty per frame), the debug OSD only calls AddOverlay once at
  // Initialize, so without a per-frame nudge here the GUI walk would not
  // re-fire after the first frame and the debug OSD would freeze.
  MarkDirty();
}

void CDebugRenderer::Flush()
{
  if (!m_isInitialized)
    return;

  m_lines.clear();
  m_overlayRenderer.SetLines(m_adapter, m_lines);
}

CDebugRenderer::CRenderer::CRenderer()
  : OVERLAY::CRenderer(),
    m_layout(std::make_unique<CTextLayout>())
{
}

CDebugRenderer::CRenderer::~CRenderer() = default;

void CDebugRenderer::CRenderer::Render(int idx, float depth)
{
  if (!m_debugOverlayStyle)
    CreateSubtitlesStyle();

  SubtitleResolution resolution;
  UpdateSubtitlePosition(resolution);

  for (const SElement& e : m_buffers[idx])
  {
    if (!e.overlay_dvd)
      continue;

    const auto& ovAss = static_cast<const CDVDOverlayLibass&>(*e.overlay_dvd);
    if (!ovAss.GetLibassHandler())
      continue;

    KODI::SUBTITLES::STYLE::renderOpts rOpts{
        GetRenderOptions(ovAss, *m_debugOverlayStyle, resolution)};
    // The subtitle position, e.g. at 0 with a manual alignment, would move the bottom aligned lines
    // to the top
    rOpts.position = 0;

    // Laying out the text is the overlay's largest cost and can take longer than a frame, so it
    // is only done when the text or the frame it is drawn in changed, and on a thread of its own.
    // Until it is done, the last text is drawn.
    if (m_textChanged || rOpts != m_textOpts)
    {
      m_layout->Request(m_adapter, m_pendingLines, ovAss.GetLibassHandler(), e.pts, rOpts,
                        m_debugOverlayStyle,
                        static_cast<int>(CServiceBroker::GetRenderSystem()->GetMaxTextureSize()));
      m_textOpts = rOpts;
      m_textChanged = false;
    }
    if (!m_ready)
      m_ready = m_layout->Take();
    // Laid out for a frame that changed since, the requested layout follows
    if (m_ready && m_ready->opts != rOpts)
    {
      // Libass reports no change for it if only the frame differs
      m_textDropped |= m_ready->changed;
      m_ready.reset();
    }

    // Uploading the new text waits while a graphic is drawn again in the same frame, so both don't
    // add up to one slow frame, but only a few frames, so the text stays current.
    constexpr unsigned int MAX_TEXT_WAIT = 3;
    if (m_ready && m_text && m_graphicsRedrawn && m_textWaited < MAX_TEXT_WAIT)
    {
      ++m_textWaited;
    }
    else if (m_ready)
    {
      m_textWaited = 0;
      const bool none = m_ready->Empty() || rOpts.frameHeight <= 0.0f;
      m_textBottom = none ? 0.0f : static_cast<float>(m_ready->bottom) / rOpts.frameHeight;
      m_textLowerTop = none || m_ready->lowerTop < 0
                           ? 1.0f
                           : static_cast<float>(m_ready->lowerTop) / rOpts.frameHeight;
      m_textRects = std::move(m_ready->rects);
      if (m_ready->Empty())
      {
        m_text.reset();
        m_textSpare.reset();
      }
      else if (m_ready->changed || m_textDropped || !m_text)
      {
#if defined(HAS_GLES)
        // Takes over the textures of the text before the shown one, as the GPU may still draw
        // from the shown one's: overwriting those stalled the render thread for 9 to 11 ms on a
        // Fire TV Stick 4K Max while the GPU was busy
        auto text = COverlay::Create(std::move(m_ready->pages), rOpts.frameWidth, rOpts.frameHeight,
                                     m_textSpare.get());
        m_textSpare = std::exchange(m_text, std::move(text));
#else
        m_text = COverlay::Create(m_ready->First(), rOpts.frameWidth, rOpts.frameHeight);
#endif
      }
      m_layoutTime = m_ready->time;
      m_textDropped = false;
      m_ready.reset();
    }

    if (m_text)
      OVERLAY::CRenderer::Render(m_text.get());
  }
  ReleaseUnused();
}

void CDebugRenderer::CRenderer::SetLines(std::shared_ptr<CSubtitlesAdapter> adapter,
                                         std::vector<std::string> lines)
{
  m_adapter = std::move(adapter);
  m_pendingLines = std::move(lines);
  m_textChanged = true;
}

void CDebugRenderer::CRenderer::ResetText()
{
  m_layout->Cancel();
  m_ready.reset();
  m_text.reset();
  m_textSpare.reset();
  m_adapter.reset();
  m_pendingLines.clear();
  m_textChanged = true;
  m_textDropped = false;
  m_textBottom = 0.0f;
  m_textLowerTop = 1.0f;
  m_textRects.clear();
}

std::optional<std::chrono::nanoseconds> CDebugRenderer::CRenderer::TakeLayoutTime()
{
  return std::exchange(m_layoutTime, std::nullopt);
}

void CDebugRenderer::CRenderer::CreateSubtitlesStyle()
{
  using namespace KODI::SUBTITLES::STYLE;
  const auto& advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();

  m_debugOverlayStyle = std::make_shared<style>();
  m_debugOverlayStyle->fontName = KODI::SUBTITLES::FONT_DEFAULT_FAMILYNAME;
  m_debugOverlayStyle->fontSize = 20.0 * advancedSettings->m_videoDebugTextSize / 100;
  m_debugOverlayStyle->marginVertical = 12;
  if (advancedSettings->m_videoDebugTextBackdrop > 0)
  {
    // One box behind the whole line. BOX draws a box per run of text, which overlap where the
    // colour changes, and casts a shadow.
    m_debugOverlayStyle->borderStyle = BorderType::SQUARE_BOX;
    m_debugOverlayStyle->backgroundOpacity = advancedSettings->m_videoDebugTextBackdrop;
  }
  static constexpr std::array<FontAlign, 4> alignments = {
      FontAlign::TOP_LEFT, FontAlign::TOP_RIGHT, FontAlign::SUB_LEFT, FontAlign::SUB_RIGHT};
  m_debugOverlayStyle->alignment = alignments[m_textPosition];
}
