/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugFrameGraph.h"

#include "DebugEvents.h"
#include "DebugFrameTime.h"
#include "ServiceBroker.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/TextureFormats.h"
#include "rendering/RenderSystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace
{
constexpr uint32_t COLOR_BACKDROP = 0x66000000;
constexpr uint32_t COLOR_GRID = 0x50FFFFFF;
constexpr uint32_t COLOR_GRID_LABEL = 0xC8FFFFFF;
constexpr uint32_t COLOR_BACKDROP_LABEL = 0xB0000000;
constexpr uint32_t COLOR_FRAME = 0xFF3DDC84;
constexpr uint32_t COLOR_I_FRAME = 0xFFFFB547;
constexpr uint32_t COLOR_B_FRAME = 0xFF3F8CFF;
constexpr uint32_t COLOR_AVERAGE = 0xFFFFFFFF;
constexpr uint32_t COLOR_CURSOR = 0xB0FFFFFF;
constexpr uint32_t COLOR_AUDIO = 0xFFFF6AD5;

constexpr double LOG_MIN = 4e3;
constexpr double LOG_MAX = 4e6;
constexpr unsigned int SWEEP_GAP = 16;
constexpr double AUDIO_BAND_SPLIT = 0.78; //!< share of the height for the video in band mode

//! 5x7 pixel glyphs for the grid labels, one row per entry, bit 4 is the left column
constexpr std::string_view GLYPH_CHARS = "0123456789.kBMbs/";
constexpr int GLYPH_WIDTH = 5;
constexpr int GLYPH_HEIGHT = 7;
constexpr std::array<std::array<uint8_t, GLYPH_HEIGHT>, 17> GLYPHS = {{
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},
    {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C},
    {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12},
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11},
    {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1E},
    {0x00, 0x00, 0x0E, 0x10, 0x0E, 0x01, 0x1E},
    {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10},
}};
//! The longest grid label, e.g. "1000 kB"
constexpr int LABEL_CHARS = 8;

//! Size of one glyph pixel, 2 on a 1080p screen
int FontSize(unsigned int width)
{
  return std::max(1, static_cast<int>(width / 960));
}

//! Width of the grid labels and their boxes, including the space before them
int LabelColumns(unsigned int width)
{
  return (LABEL_CHARS * (GLYPH_WIDTH + 1) + 6) * FontSize(width);
}

std::string FormatSize(double bytes)
{
  if (bytes >= 1e6)
    return StringUtils::Format("{:g} MB", std::round(bytes / 1e5) / 10);
  return StringUtils::Format("{:.0f} kB", bytes / 1e3);
}

//! Round up to 1, 2 or 5 times a power of ten
double NiceCeil(double value)
{
  if (value <= 0.0)
    return 1.0;
  const double magnitude = std::pow(10.0, std::floor(std::log10(value)));
  for (const double step : {1.0, 2.0, 5.0, 10.0})
  {
    if (step * magnitude >= value)
      return step * magnitude;
  }
  return 10.0 * magnitude;
}

//! Sort inclusive column intervals and join overlapping or adjacent ones
void MergeIntervals(std::vector<std::pair<int, int>>& intervals)
{
  if (intervals.empty())
    return;
  std::sort(intervals.begin(), intervals.end());
  size_t merged = 0;
  for (size_t i = 0; i < intervals.size(); ++i)
  {
    if (merged > 0 && intervals[i].first <= intervals[merged - 1].second + 1)
      intervals[merged - 1].second = std::max(intervals[merged - 1].second, intervals[i].second);
    else
      intervals[merged++] = intervals[i];
  }
  intervals.resize(merged);
}

//! Bytes the texture takes on the GPU, including padding, when the whole texture is uploaded
size_t TextureBytes(const CTexture& texture)
{
  return static_cast<size_t>(texture.GetTextureWidth()) * texture.GetTextureHeight() * 4;
}

//! Remove the columns [first, last] from sorted, merged [first, last] intervals
void RemoveInterval(std::vector<std::pair<int, int>>& intervals, int first, int last)
{
  std::vector<std::pair<int, int>> kept;
  for (const auto& [a, b] : intervals)
  {
    if (b < first || a > last)
    {
      kept.emplace_back(a, b);
      continue;
    }
    if (a < first)
      kept.emplace_back(a, first - 1);
    if (b > last)
      kept.emplace_back(last + 1, b);
  }
  intervals.swap(kept);
}
} // namespace

CDebugFrameGraph::CDebugFrameGraph(CDebugDrawThread& drawThread) : m_drawThread(drawThread)
{
}

CDebugFrameGraph::~CDebugFrameGraph()
{
  m_job.Wait();
}

void CDebugFrameGraph::SetFrames(const DEBUG_INFO_FRAMES& frames)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  m_heightPercent = settings->m_videoDebugGraphHeight;
  const bool changed = settings->m_videoDebugGraphLogScale != m_pendingLogScale ||
                       settings->m_videoDebugGraphSweep != m_pendingSweep ||
                       settings->m_videoDebugGraphAudio != m_pendingAudioMode;
  if (changed)
  {
    m_pendingLogScale = settings->m_videoDebugGraphLogScale;
    m_pendingSweep = settings->m_videoDebugGraphSweep;
    m_pendingAudioMode = settings->m_videoDebugGraphAudio;
  }

  // A changed setting needs the packets again, as the last ones were moved to the drawing
  if (frames.serial == m_setSerial && !changed)
    return;
  m_setSerial = frames.serial;
  m_pendingFrames = frames;
  m_hasPending = true;
}

double CDebugFrameGraph::PacketRate() const
{
  const double fps = m_frames.fps > 0.0f ? static_cast<double>(m_frames.fps) : 24.0;
  // Over the last couple of seconds of packets, as far as their time stamps go back unbroken
  const auto& frames = m_frames.frames;
  const size_t wanted = static_cast<size_t>(std::lround(2 * fps));
  if (frames.size() < 2 || !std::isfinite(frames.back().time))
    return fps;
  size_t first = frames.size() - 1;
  while (first > 0 && frames.size() - first <= wanted && std::isfinite(frames[first - 1].time) &&
         frames[first - 1].time <= frames[first].time)
    --first;
  const double span = frames.back().time - frames[first].time;
  const size_t packets = frames.size() - 1 - first;
  if (packets < 2 || span <= 0.0)
    return fps;
  return static_cast<double>(packets) / span;
}

unsigned int CDebugFrameGraph::AverageWindow() const
{
  const double rate = m_packetRate > 0.0 ? m_packetRate : 24.0;
  return std::max(1u, static_cast<unsigned int>(std::lround(rate)));
}

size_t CDebugFrameGraph::VisibleCount() const
{
  if (m_width == 0)
    return m_frames.frames.size();

  // In sweep mode the oldest columns ahead of the cursor stay empty
  const size_t columns = m_sweep && m_width > SWEEP_GAP ? m_width - SWEEP_GAP : m_width;
  return std::min(m_frames.frames.size(), columns);
}

double CDebugFrameGraph::AudioScaleMax() const
{
  if (m_audioMaxValid && m_audioMaxSerial == m_frames.serial && m_audioMaxWidth == m_width &&
      m_audioMaxSweep == m_sweep && m_audioMaxMode == m_audioMode)
    return m_cachedAudioMax;

  const auto& rates = m_frames.audioRates;
  double result = 0.0;
  if (m_audioMode != 0 && rates.size() == m_frames.frames.size())
  {
    double maxRate = -1.0;
    for (size_t i = rates.size() - VisibleCount(); i < rates.size(); ++i)
    {
      if (!std::isnan(rates[i]))
        maxRate = std::max(maxRate, static_cast<double>(rates[i]));
    }
    if (maxRate >= 0.0)
      result = NiceCeil(maxRate * 1.1);
  }

  m_audioMaxSerial = m_frames.serial;
  m_audioMaxWidth = m_width;
  m_audioMaxSweep = m_sweep;
  m_audioMaxMode = m_audioMode;
  m_cachedAudioMax = result;
  m_audioMaxValid = true;
  return result;
}

std::string CDebugFrameGraph::BuildLegend() const
{
  const auto& frames = m_frames.frames;
  if (frames.empty())
    return {};

  const size_t shown = VisibleCount();
  double peak = 0.0;
  size_t iCount = 0;
  size_t pCount = 0;
  size_t bCount = 0;
  for (size_t i = frames.size() - shown; i < frames.size(); ++i)
  {
    peak = std::max(peak, static_cast<double>(frames[i].size));
    switch (frames[i].type)
    {
      case 'I':
        ++iCount;
        break;
      case 'P':
        ++pCount;
        break;
      case 'B':
        ++bCount;
        break;
      default:
        break;
    }
  }

  const size_t window = std::min<size_t>(AverageWindow(), frames.size());
  double sum = 0.0;
  for (size_t i = frames.size() - window; i < frames.size(); ++i)
    sum += frames[i].size;
  const double rate = sum / static_cast<double>(window) * m_packetRate * 8 / 1e6;

  std::string types;
  if (pCount > 0 || bCount > 0)
  {
    const double total = static_cast<double>(iCount + pCount + bCount);
    types = StringUtils::Format(
        "{{\\c&H47B5FF&}}I {:.1f}% {{\\c&H84DC3D&}}P {:.1f}% {{\\c&HFF8C3F&}}B {:.1f}%{{\\c}}",
        100.0 * static_cast<double>(iCount) / total, 100.0 * static_cast<double>(pCount) / total,
        100.0 * static_cast<double>(bCount) / total);
  }
  else
  {
    types = "{\\c&H47B5FF&}keyframes{\\c}";
  }

  std::string audio;
  if (const double scaleMax = AudioScaleMax(); scaleMax > 0.0)
  {
    const auto& rates = m_frames.audioRates;
    const auto latest =
        std::find_if(rates.rbegin(), rates.rend(), [](float rate) { return !std::isnan(rate); });
    audio = StringUtils::Format(", {{\\c&HD56AFF&}}audio {:.1f} Mb/s (0-{:g} Mb/s){{\\c}}",
                                static_cast<double>(*latest), scaleMax);
  }

  // Seeks and dialogs are keyed always, the rarer events when the graph shows them
  uint8_t events = KODI::DEBUG_EVENTS::SEEK | KODI::DEBUG_EVENTS::DIALOG;
  for (size_t i = frames.size() - shown; i < frames.size(); ++i)
    events |= frames[i].events;
  audio += ", " + KODI::DEBUG_EVENTS::Key(events);

  std::string strongestRate;
  if (const auto strongest = FindStrongest())
    strongestRate = StringUtils::Format("1 s max {:.1f} Mb/s, ", strongest->rate);

  // The frame types and the audio are written in the colours of their dots and line
  return StringUtils::Format("Frame sizes ({}, {}): peak {:.2f} MB, 1 s avg {:.1f} Mb/s, {}{}{}",
                             m_logScale ? "log" : "lin", m_sweep ? "sweep" : "scroll", peak / 1e6,
                             rate, strongestRate, types, audio);
}

bool CDebugFrameGraph::Render(const CRect& view, bool update)
{
  m_drawTime = {};
  m_drawCpu = {};
  m_uploadedRects = 0;
  m_uploadedBytes = 0;
  if (view.IsEmpty())
    return false;

  // Upload a finished drawing, a large one over several frames. The next drawing waits until it
  // is uploaded, as it draws into the same pixels.
  if (m_job.TakeDone())
  {
    m_drawTime = m_job.Time();
    m_drawCpu = m_job.CpuTime();
    if (!m_dirty.empty() && !m_buffers[0].tiles.empty())
    {
      QueueUpload();
    }
    else
    {
      m_legend = m_drawnLegend;
      m_shownCount = m_drawnCount;
      m_shownSweep = m_sweep;
    }
    m_dirty.clear();
  }
  if (m_uploading)
    UploadQueued();
  const bool uploaded = m_uploadedRects > 0;

  if (m_job.Busy() || m_uploading)
  {
    DrawFront(view);
    return uploaded;
  }

  if (m_hasPending)
  {
    if (m_pendingLogScale != m_logScale || m_pendingSweep != m_sweep ||
        m_pendingAudioMode != m_audioMode)
    {
      m_logScale = m_pendingLogScale;
      m_sweep = m_pendingSweep;
      m_audioMode = m_pendingAudioMode;
      m_redrawAll = true;
    }
    // Not told by a lower count, as more packets can have come since
    if (m_pendingFrames.restarts != m_frames.restarts)
      m_redrawAll = true;
  }
  const DEBUG_INFO_FRAMES& next = m_hasPending ? m_pendingFrames : m_frames;
  if (next.frames.empty())
    return uploaded;

  const unsigned int maxWidth =
      std::max(CServiceBroker::GetRenderSystem()->GetMaxTextureSize(), 1u);
  const unsigned int width = std::min(
      {static_cast<unsigned int>(std::max(view.Width(), 1.0f)), DEBUG_INFO_FRAMES_MAX, maxWidth});
  // Edges are rounded, so the text's rows moving by a few pixels between lines with and without
  // descenders don't create the graph anew
  constexpr float ROUND = 16.0f;
  m_bottomOffset =
      m_textLowerTop < 1.0f
          ? std::ceil((view.Height() * (1.0f - m_textLowerTop) + view.Height() * FIT_GAP) / ROUND) *
                ROUND
          : 0.0f;
  const float minHeight = view.Height() * static_cast<float>(FIT_MIN_PERCENT) / 100;
  const float available = std::max(view.Height() - m_bottomOffset, minHeight);
  unsigned int height =
      std::max(static_cast<unsigned int>(
                   std::min(view.Height() * static_cast<float>(m_heightPercent) / 100, available)),
               1u);
  if (m_heightPercent == HEIGHT_FIT)
  {
    // From a small gap below the text down
    const float top =
        std::ceil((view.Height() * m_textBottom + view.Height() * FIT_GAP) / ROUND) * ROUND;
    height = static_cast<unsigned int>(std::max(available - top, minHeight));
  }

  if (width != m_width || height != m_height || m_buffers[0].tiles.empty())
  {
    m_width = width;
    m_height = height;
    m_pixels.assign(static_cast<size_t>(width) * height, 0);
    m_frontReady = false;
    const unsigned int tileCount = (width + TILE_WIDTH - 1) / TILE_WIDTH;
    for (auto& buffer : m_buffers)
    {
      // Only the objects, their storage is created when a tile is first uploaded
      buffer = Buffer{};
      for (unsigned int tile = 0; tile < tileCount; ++tile)
      {
        const unsigned int tileWidth = std::min(TILE_WIDTH, width - tile * TILE_WIDTH);
        buffer.tiles.push_back(CTexture::CreateTexture(tileWidth, height, XB_FMT_A8R8G8B8));
        if (!buffer.tiles.back())
        {
          for (auto& failed : m_buffers)
            failed = Buffer{};
          m_dirty.clear();
          return false;
        }
      }
      buffer.allocated.assign(tileCount, false);
    }
    m_front = 0;
    m_dirty.clear();
    m_redrawAll = true;
  }

  if ((update && m_hasPending) || m_redrawAll)
  {
    if (m_hasPending)
    {
      m_frames = std::move(m_pendingFrames);
      m_pendingFrames = DEBUG_INFO_FRAMES{};
      m_hasPending = false;
      m_packetRate = PacketRate();
    }
    m_job.Start(m_drawThread,
                [this]
                {
                  m_dirty.clear();
                  DrawChanged();
                  m_drawnLegend = BuildLegend();
                });
  }

  DrawFront(view);
  return uploaded;
}

void CDebugFrameGraph::DrawFront(const CRect& view) const
{
  const Buffer& buffer = m_buffers[m_front];
  if (buffer.tiles.empty() || !m_frontReady)
    return;

  const float bottom = view.y2 - m_bottomOffset;
  const float top = bottom - static_cast<float>(m_height);
  // In scroll mode the newest drawn column is at the right edge, so column c is shown at
  // (c + shift) % width, and a tile may wrap around to the left edge
  const unsigned int shift =
      m_shownSweep ? 0 : static_cast<unsigned int>((m_width - m_shownCount % m_width) % m_width);
  for (size_t tile = 0; tile < buffer.tiles.size(); ++tile)
  {
    const CTexture& texture = *buffer.tiles[tile];
    const unsigned int first = static_cast<unsigned int>(tile) * TILE_WIDTH;
    const unsigned int columns = texture.GetWidth();
    // The texture may be padded, e.g. to a power of two
    const float u = 1.0f / static_cast<float>(texture.GetTextureWidth());
    const float v = static_cast<float>(m_height) / static_cast<float>(texture.GetTextureHeight());
    const auto draw = [&](unsigned int from, unsigned int count, unsigned int screenX)
    {
      const CRect rect(view.x1 + static_cast<float>(screenX), top,
                       view.x1 + static_cast<float>(screenX + count), bottom);
      const CRect coords(static_cast<float>(from) * u, 0.0f, static_cast<float>(from + count) * u,
                         v);
      CGUITexture::DrawQuad(rect, 0xFFFFFFFF, buffer.tiles[tile].get(), &coords, -1.0f);
    };
    const unsigned int screenX = (first + shift) % m_width;
    const unsigned int beforeWrap = std::min(columns, m_width - screenX);
    draw(0, beforeWrap, screenX);
    if (beforeWrap < columns)
      draw(beforeWrap, columns - beforeWrap, 0);
  }
}

void CDebugFrameGraph::QueueUpload()
{
  // A buffer that was never uploaded is filled whole, also over several frames
  size_t target = m_front;
  if (m_buffers[m_front].initialized)
    target = (m_front + 1) % BUFFER_COUNT;
  for (size_t i = 0; i < BUFFER_COUNT; ++i)
  {
    if (i != target && m_buffers[i].initialized)
      m_buffers[i].missed.insert(m_buffers[i].missed.end(), m_dirty.begin(), m_dirty.end());
  }

  Buffer& buffer = m_buffers[target];
  m_uploadQueue = buffer.missed;
  m_uploadQueue.insert(m_uploadQueue.end(), m_dirty.begin(), m_dirty.end());
  MergeIntervals(m_uploadQueue);
  buffer.missed.clear();
  m_dirty.clear();
  m_uploadTarget = target;
  m_uploading = true;

  if (!buffer.initialized)
  {
    // At a 4K GUI and 80% height a buffer is 26 MB, which took up to half a second to upload in
    // one frame on a Fire TV Stick 4K Max, so it is filled like any other change
    buffer.initialized = true;
    m_uploadQueue = {{0, static_cast<int>(m_width) - 1}};
  }
}

void CDebugFrameGraph::UploadQueued()
{
  Buffer& buffer = m_buffers[m_uploadTarget];
  const auto* pixels = reinterpret_cast<const unsigned char*>(m_pixels.data());
  // As many columns as fit into the time per frame at the speed measured so far. The first
  // uploads into a new texture were about five times slower than later ones on a Fire TV Stick
  // 4K Max, so a fixed number of columns either takes far too long at first or is needlessly
  // small later.
  int budget = std::clamp(static_cast<int>(UPLOAD_TIME_MS / m_uploadMsPerColumn),
                          MIN_UPLOAD_COLUMNS, MAX_UPLOAD_COLUMNS);
  bool createdTile = false;
  while (!m_uploadQueue.empty() && budget > 0)
  {
    auto& [first, last] = m_uploadQueue.front();
    const size_t tile = static_cast<size_t>(first) / TILE_WIDTH;
    const int tileFirst = static_cast<int>(tile * TILE_WIDTH);
    const int tileLast = tileFirst + static_cast<int>(buffer.tiles[tile]->GetWidth()) - 1;
    CTexture& texture = *buffer.tiles[tile];

    // At most one new tile per frame, as its first upload is the slow one
    const bool create = !buffer.allocated[tile];
    if (create && createdTile)
      break;
    if (create)
    {
      texture.AllocateStorage(texture.GetWidth(), m_height, XB_FMT_A8R8G8B8);
      buffer.allocated[tile] = true;
      createdTile = true;
    }

    const int end = std::min({last, first + budget - 1, tileLast});
    const unsigned int x = static_cast<unsigned int>(first);
    const unsigned int width = static_cast<unsigned int>(end - first + 1);
    const auto uploadStart = std::chrono::steady_clock::now();
    const bool partial = texture.UploadRect(x - static_cast<unsigned int>(tileFirst), 0, width,
                                            m_height, m_width * 4, pixels + x * 4);
    // A new tile's first upload says nothing about the speed of later ones
    if (!create)
    {
      const double perColumn =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - uploadStart)
              .count() /
          width;
      // Follows a change of speed within a few uploads, without jumping on a single slow one
      m_uploadMsPerColumn = std::max(0.7 * m_uploadMsPerColumn + 0.3 * perColumn, 1e-4);
    }
    if (!m_loggedUploadMode)
    {
      if (partial)
        CLog::LogF(LOGINFO, "Frame graph: using partial texture uploads");
      else
        CLog::LogF(LOGINFO, "Frame graph: partial texture upload unavailable, using full uploads");
      m_loggedUploadMode = true;
    }
    if (!partial)
    {
      // The whole tile instead, and nothing more of it from the queue
      // Packed, as Update() copies whole rows of the texture, which can be padded
      const size_t tileWidth = texture.GetWidth();
      std::vector<uint32_t> tilePixels(tileWidth * m_height);
      for (size_t y = 0; y < m_height; ++y)
        std::copy_n(m_pixels.begin() + static_cast<std::ptrdiff_t>(y * m_width + tileFirst),
                    tileWidth, tilePixels.begin() + static_cast<std::ptrdiff_t>(y * tileWidth));
      texture.Update(texture.GetWidth(), m_height, texture.GetWidth() * 4, XB_FMT_A8R8G8B8,
                     reinterpret_cast<const unsigned char*>(tilePixels.data()), true);
      m_uploadedBytes += TextureBytes(texture);
      ++m_uploadedRects;
      RemoveInterval(m_uploadQueue, tileFirst, tileLast);
      budget -= static_cast<int>(texture.GetWidth());
      continue;
    }
    m_uploadedBytes += static_cast<size_t>(width) * m_height * 4;
    ++m_uploadedRects;
    budget -= static_cast<int>(width);
    if (end == last)
      m_uploadQueue.erase(m_uploadQueue.begin());
    else
      first = end + 1;
  }

  // The buffer is complete, show it
  if (m_uploadQueue.empty())
  {
    m_front = m_uploadTarget;
    m_frontReady = true;
    m_uploading = false;
    m_legend = m_drawnLegend;
    m_shownCount = m_drawnCount;
    m_shownSweep = m_sweep;
  }
}

void CDebugFrameGraph::Reset()
{
  m_job.Wait();
  m_job.TakeDone();
  m_pendingFrames = DEBUG_INFO_FRAMES{};
  m_setSerial = 0;
  m_hasPending = false;
  m_legend.clear();
  m_drawnLegend.clear();
  m_shownCount = 0;
  m_uploadQueue.clear();
  m_uploading = false;
  m_frontReady = false;
  m_frames = DEBUG_INFO_FRAMES{};
  m_packetRate = 0.0;
  // Assigning {} would keep the capacity
  m_pixels = std::vector<uint32_t>();
  for (auto& buffer : m_buffers)
    buffer = Buffer{};
  m_dirty.clear();
  m_front = 0;
  m_width = 0;
  m_height = 0;
  m_drawnCount = 0;
  m_drawnAudioRates.clear();
  m_drawnStrongestEnd.reset();
  m_audioMaxValid = false;
  m_strongestValid = false;
  m_redrawAll = true;
}

double CDebugFrameGraph::LinearMax() const
{
  const auto& frames = m_frames.frames;
  double linearMax = 1.0;
  for (size_t i = frames.size() - VisibleCount(); i < frames.size(); ++i)
    linearMax = std::max(linearMax, static_cast<double>(frames[i].size));
  return linearMax * 1.05;
}

std::optional<CDebugFrameGraph::Strongest> CDebugFrameGraph::FindStrongest() const
{
  if (m_strongestValid && m_strongestSerial == m_frames.serial && m_strongestWidth == m_width &&
      m_strongestSweep == m_sweep)
    return m_cachedStrongest;

  const auto& frames = m_frames.frames;
  const size_t window = AverageWindow();
  const size_t count = VisibleCount();
  std::optional<Strongest> result;
  if (count >= window)
  {
    // Only seconds whose packets are all shown, so the marker lies within the graph
    const size_t first = frames.size() - count;
    double sum = 0.0;
    for (size_t i = first; i < first + window; ++i)
      sum += frames[i].size;
    Strongest strongest{first + window - 1, sum, 0.0, {}, 0, 0, 0, 0};
    for (size_t i = first + window; i < frames.size(); ++i)
    {
      sum += frames[i].size;
      sum -= frames[i - window].size;
      if (sum > strongest.sum)
        strongest = {i, sum, 0.0, {}, 0, 0, 0, 0};
    }

    strongest.rate = strongest.sum / static_cast<double>(window) * m_packetRate * 8 / 1e6;
    strongest.label = StringUtils::Format("{:.1f} Mb/s", strongest.rate);

    if (m_width > 0)
    {
      // The bracket spans the second's packets and the label is centred on it, but kept on the
      // screen, whose left edge is the oldest column in scroll mode, so it isn't split between
      // both edges
      const int font = FontSize(m_width);
      const int w = static_cast<int>(m_width);
      strongest.start =
          static_cast<int>((m_frames.count - frames.size() + strongest.end + 1 - window) % m_width);
      const int end = strongest.start + static_cast<int>(window) - 1;
      const int labelWidth =
          static_cast<int>(strongest.label.size()) * (GLYPH_WIDTH + 1) * font + font;
      const int centre = (strongest.start + end) / 2;
      const int edge = m_sweep ? 0 : static_cast<int>(m_frames.count % m_width);
      const int onScreen = ((centre - edge) % w + w) % w;
      const int left = std::clamp(onScreen - labelWidth / 2, font, std::max(font, w - labelWidth));
      strongest.labelLeft = centre + left - onScreen;
      strongest.from = std::min(strongest.start, strongest.labelLeft - font);
      strongest.to = std::max(end, strongest.labelLeft + labelWidth);
    }
    result = std::move(strongest);
  }

  m_strongestSerial = m_frames.serial;
  m_strongestWidth = m_width;
  m_strongestSweep = m_sweep;
  m_cachedStrongest = result;
  m_strongestValid = true;
  return result;
}

void CDebugFrameGraph::DrawChanged()
{
  const int w = static_cast<int>(m_width);
  const uint64_t count = m_frames.count;
  // The first packet to draw again, counted like count: with the previous newest ones, or from
  // where the audio wasn't decoded yet the last time or has got more packets since
  const uint64_t oldest = count - m_frames.frames.size();
  uint64_t firstChanged = m_drawnCount;
  if (m_audioMode != 0)
  {
    const uint64_t drawnOldest = m_drawnCount - m_drawnAudioRates.size();
    for (uint64_t i = std::max(oldest, drawnOldest);
         i < m_drawnCount && i - oldest < m_frames.audioRates.size(); ++i)
    {
      const float rate = m_frames.audioRates[static_cast<size_t>(i - oldest)];
      // Old audio is forgotten before the frames are, but stays drawn
      if (!std::isnan(rate) && rate != m_drawnAudioRates[static_cast<size_t>(i - drawnOldest)])
      {
        firstChanged = i;
        break;
      }
    }
  }
  if (!m_redrawAll && count == m_drawnCount && firstChanged == m_drawnCount)
    return;
  firstChanged = std::min(firstChanged, count);

  const double linearMax = m_logScale ? 0.0 : LinearMax();
  const double audioMax = AudioScaleMax();
  const auto strongest = FindStrongest();

  // Columns from, wrapping around at the right edge
  const auto drawColumns = [&](int from, int length)
  {
    if (length >= w)
    {
      Draw(0, w - 1, linearMax, audioMax, strongest);
      return;
    }
    from = (from % w + w) % w;
    const int last = from + length - 1;
    Draw(from, std::min(last, w - 1), linearMax, audioMax, strongest);
    if (last >= w)
      Draw(0, last - w, linearMax, audioMax, strongest);
  };

  // A scale change moves everything, and so does more than a screen width of new packets
  if (m_redrawAll || linearMax != m_drawnLinearMax || audioMax != m_drawnAudioMax ||
      count - firstChanged + SWEEP_GAP + LabelColumns(m_width) + 5 >= m_width)
  {
    Draw(0, w - 1, linearMax, audioMax, strongest);
  }
  else
  {
    // The new and changed packets, the one before and the dots reaching into them, and in
    // sweep mode the cursor and the gap ahead of it
    const int first = static_cast<int>((firstChanged + m_width - 3) % m_width);
    // In scroll mode also the grid labels, which move with the oldest column
    const int length = static_cast<int>(count - firstChanged) + 5 +
                       (m_sweep ? static_cast<int>(SWEEP_GAP) : LabelColumns(m_width));
    drawColumns(first, length);

    // When another second becomes the strongest, its marker moves, and so does its label at the
    // screen's edge in scroll mode
    const std::optional<uint64_t> strongestEnd =
        strongest ? std::optional<uint64_t>(count - m_frames.frames.size() + strongest->end)
                  : std::nullopt;
    if (strongestEnd != m_drawnStrongestEnd ||
        (strongest &&
         (strongest->from != m_drawnStrongestFrom || strongest->to != m_drawnStrongestTo)))
    {
      if (m_drawnStrongestEnd)
        drawColumns(m_drawnStrongestFrom, m_drawnStrongestTo - m_drawnStrongestFrom + 1);
      if (strongest)
        drawColumns(strongest->from, strongest->to - strongest->from + 1);
    }
  }

  m_redrawAll = false;
  m_drawnCount = count;
  m_drawnAudioRates = m_frames.audioRates;
  m_drawnLinearMax = linearMax;
  m_drawnAudioMax = audioMax;
  m_drawnStrongestEnd.reset();
  if (strongest)
  {
    m_drawnStrongestEnd = count - m_frames.frames.size() + strongest->end;
    m_drawnStrongestFrom = strongest->from;
    m_drawnStrongestTo = strongest->to;
  }
}

void CDebugFrameGraph::Draw(
    int x1, int x2, double linearMax, double audioMax, const std::optional<Strongest>& strongest)
{
  if (x1 > x2)
    return;

  const int w = static_cast<int>(m_width);
  const int h = static_cast<int>(m_height);
  const auto& frames = m_frames.frames;

  for (int y = 0; y < h; ++y)
  {
    auto row = m_pixels.begin() + static_cast<ptrdiff_t>(y) * w;
    std::fill(row + x1, row + x2 + 1, COLOR_BACKDROP);
  }
  m_dirty.emplace_back(x1, x2);

  const auto put = [&](int x, int y, uint32_t color)
  {
    if (x >= x1 && x <= x2 && y >= 0 && y < h)
      m_pixels[static_cast<size_t>(y) * w + x] = color;
  };
  const auto vline = [&](int x, int y1, int y2, uint32_t color)
  {
    for (int y = std::min(y1, y2); y <= std::max(y1, y2); ++y)
      put(x, y, color);
  };

  const size_t count = VisibleCount();
  const size_t first = frames.size() - count;

  // In band mode the video uses the upper part and the audio gets its own band below
  const bool band = audioMax > 0.0 && m_audioMode == 2;
  const int videoHeight =
      band ? std::max(1, static_cast<int>(std::lround(h * AUDIO_BAND_SPLIT))) : h;

  const double logMin = std::log(LOG_MIN);
  const double logRange = std::log(LOG_MAX) - logMin;
  const auto toY = [&](double size)
  {
    double ratio =
        m_logScale ? (std::log(std::max(size, LOG_MIN)) - logMin) / logRange : size / linearMax;
    ratio = std::clamp(ratio, 0.0, 1.0);
    return videoHeight - 1 - static_cast<int>(std::lround(ratio * (videoHeight - 1)));
  };
  const auto toX = [&](size_t i)
  { return static_cast<int>((m_frames.count - frames.size() + i) % m_width); };

  // Only the shown packets in columns x1 to x2 and those whose dots reach into them are drawn.
  // A column holds at most one shown packet.
  constexpr int DOT_REACH = 2;
  std::vector<size_t> indices;
  if (count > 0)
  {
    const bool all = x2 - x1 + 1 + 2 * DOT_REACH >= w;
    const int firstX = toX(first);
    indices.reserve(all ? count : static_cast<size_t>(x2 - x1 + 1 + 2 * DOT_REACH));
    for (int x = all ? 0 : x1 - DOT_REACH; x <= (all ? w - 1 : x2 + DOT_REACH); ++x)
    {
      const size_t i = first + static_cast<size_t>((x - firstX + 2 * w) % w);
      if (i < frames.size())
        indices.push_back(i);
    }
  }

  std::vector<double> gridSizes;
  if (m_logScale)
    gridSizes = {1e4, 1e5, 1e6};
  else
    gridSizes = {linearMax / 4, linearMax / 2, linearMax * 3 / 4, linearMax};

  for (const double size : gridSizes)
  {
    const int y = toY(size);
    for (int x = x1; x <= x2; ++x)
      put(x, y, COLOR_GRID);
  }

  // Events behind everything else, at the first packet after them
  for (const size_t i : indices)
  {
    if (frames[i].events)
      vline(toX(i), 0, h - 1, KODI::DEBUG_EVENTS::Color(frames[i].events));
  }

  // Draw the frequent small frames first so I-frames stay visible on top
  for (const char type : {'B', 'P', 'I'})
  {
    const int radius = type == 'I' ? 2 : 1;
    const uint32_t color =
        type == 'I' ? COLOR_I_FRAME : (type == 'B' ? COLOR_B_FRAME : COLOR_FRAME);
    for (const size_t i : indices)
    {
      // Frames of unknown type are drawn like P-frames
      const char frameType = frames[i].type ? frames[i].type : 'P';
      if (frameType != type)
        continue;
      const int x = toX(i);
      const int y = toY(frames[i].size);
      for (int dx = -radius; dx <= radius; ++dx)
      {
        // Keep dots within the shown packets, as columns wrap around at the edges
        const auto position = static_cast<ptrdiff_t>(i - first) + dx;
        if (position < 0 || position >= static_cast<ptrdiff_t>(count))
          continue;
        for (int dy = -radius; dy <= radius; ++dy)
          put((x + dx + w) % w, y + dy, color);
      }
    }
  }

  // The sum of the window up to packet i, carried on from packet i - 1 where possible. The sizes
  // are integers, so the sums are exact either way.
  const size_t window = AverageWindow();
  double sum = 0.0;
  size_t summed = frames.size();
  int prevY = 0;
  size_t prevYIndex = frames.size();
  for (const size_t i : indices)
  {
    if (summed + 1 == i)
    {
      sum += frames[i].size;
      if (i >= window)
        sum -= frames[i - window].size;
    }
    else
    {
      sum = 0.0;
      for (size_t j = i + 1 - std::min(i + 1, window); j <= i; ++j)
        sum += frames[j].size;
    }
    summed = i;
    if (i + 1 < window)
      continue;

    const int y = toY(sum / static_cast<double>(window));
    // Join the line of the previous packet, if it has one
    int fromY = y;
    if (i > first && i >= window)
    {
      if (prevYIndex + 1 == i)
        fromY = prevY;
      else
        fromY = toY((sum - frames[i].size + frames[i - window].size) / static_cast<double>(window));
    }
    prevY = y;
    prevYIndex = i;
    const int x = toX(i);
    vline(x, fromY, y, COLOR_AVERAGE);
    vline(x, fromY + 1, y + 1, COLOR_AVERAGE);
  }

  if (audioMax > 0.0)
  {
    const int audioTop = band ? videoHeight + 4 : 0;
    if (band)
    {
      for (int x = x1; x <= x2; ++x)
        put(x, videoHeight + 1, COLOR_GRID);
    }

    const auto& rates = m_frames.audioRates;
    const auto toAudioY = [&](size_t i)
    {
      const double ratio = std::clamp(static_cast<double>(rates[i]) / audioMax, 0.0, 1.0);
      return h - 1 - static_cast<int>(std::lround(ratio * (h - 1 - audioTop)));
    };
    for (const size_t i : indices)
    {
      if (std::isnan(rates[i]))
        continue;
      const int y = toAudioY(i);
      const int fromY = i > first && !std::isnan(rates[i - 1]) ? toAudioY(i - 1) : y;
      const int x = toX(i);
      vline(x, fromY, y, COLOR_AUDIO);
      vline(x, fromY - 1, y - 1, COLOR_AUDIO);
    }
  }

  const int font = FontSize(m_width);
  // A dark box behind a label keeps it readable over the dots
  const auto text = [&](int left, int top, const std::string& label)
  {
    const int labelWidth = static_cast<int>(label.size()) * (GLYPH_WIDTH + 1) * font + font;
    for (int y = top - font; y < top + (GLYPH_HEIGHT + 1) * font; ++y)
      for (int x = left - font; x < left + labelWidth; ++x)
        put((x % w + w) % w, y, COLOR_BACKDROP_LABEL);

    int x = left;
    for (const char c : label)
    {
      const auto glyph = GLYPH_CHARS.find(c);
      for (int row = 0; glyph != std::string_view::npos && row < GLYPH_HEIGHT; ++row)
        for (int col = 0; col < GLYPH_WIDTH; ++col)
          if (GLYPHS[glyph][row] & (0x10 >> col))
            for (int dy = 0; dy < font; ++dy)
              for (int dx = 0; dx < font; ++dx)
                put(((x + col * font + dx) % w + w) % w, top + row * font + dy, COLOR_GRID_LABEL);
      x += (GLYPH_WIDTH + 1) * font;
    }
  };

  // The labels stay at the left edge of the screen, which in scroll mode is the oldest column
  const int labelX = (m_sweep ? 0 : static_cast<int>(m_frames.count % m_width)) + 4 * font;
  for (const double size : gridSizes)
  {
    const int top = toY(size) - (GLYPH_HEIGHT + 2) * font;
    if (top >= 0)
      text(labelX, top, FormatSize(size));
  }

  // A bracket over the strongest second, right above its peak in the white line, with its rate
  // above it. Both go below the line if there is no room above.
  if (strongest)
  {
    const int peak = toY(strongest->sum / static_cast<double>(window));
    const bool above = peak - 14 * font >= 0;
    const int bracketY = above ? peak - 4 * font : peak + 1 + 4 * font;
    const int tickY = above ? bracketY + 2 * font : bracketY - 2 * font;
    const int end = strongest->start + static_cast<int>(window) - 1;
    for (int t = 0; t < font; ++t)
    {
      const int y = above ? bracketY - t : bracketY + t;
      for (int x = strongest->start; x <= end; ++x)
        put(x % w, y, COLOR_AVERAGE);
      vline((strongest->start + t) % w, y, tickY, COLOR_AVERAGE);
      vline((end - t) % w, y, tickY, COLOR_AVERAGE);
    }
    text(strongest->labelLeft, above ? bracketY - 9 * font : bracketY + 2 * font, strongest->label);
  }

  if (m_sweep && count > 0)
    vline((toX(frames.size() - 1) + 1) % w, 0, h - 1, COLOR_CURSOR);
}
