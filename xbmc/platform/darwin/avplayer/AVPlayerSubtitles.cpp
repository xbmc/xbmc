/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AVPlayerSubtitles.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/DVDSubtitles/DVDFactorySubtitle.h"
#include "cores/VideoPlayer/DVDSubtitles/DVDSubtitleParser.h"
#include "cores/VideoPlayer/DVDSubtitles/SubtitlesAdapter.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRenderer.h"
#include "jobs/JobManager.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <mutex>
#include <vector>

namespace
{
using Overlays = std::vector<std::shared_ptr<CDVDOverlay>>;

constexpr int NONE = -1;
constexpr int CUES = -2;
// A cue ends when the next one is given. This is for one that is never followed.
constexpr double CUE_SECONDS_MAX = 30.0;

struct Track
{
  std::string path;
  ExternalStreamInfo info;
};

Overlays Load(const std::string& file)
{
  Overlays overlays;
  std::string path = file;
  std::unique_ptr<CDVDSubtitleParser> parser(CDVDFactorySubtitle::CreateParser(path));
  CDVDStreamInfo hints;
  if (!parser || !parser->Open(hints))
  {
    CLog::Log(LOGERROR, "CAVPlayerSubtitles: cannot read {}", CURL::GetRedacted(file));
    return overlays;
  }
  parser->Reset();
  while (std::shared_ptr<CDVDOverlay> overlay = parser->Parse(0.0))
    overlays.emplace_back(std::move(overlay));
  return overlays;
}
} // namespace

struct CAVPlayerSubtitles::State
{
  std::mutex mutex;
  std::vector<Track> tracks;
  Overlays overlays;
  int selected{NONE};
  CSubtitlesAdapter cues;
  std::shared_ptr<CDVDOverlay> cueOverlay;
  int cue{NO_SUBTITLE_ID};
  // Counts selections, so that a file that finishes loading late is not shown
  unsigned int selection{0};
  bool changed{false};
  float delay{0.0f};
};

struct CAVPlayerSubtitles::Renderer
{
  OVERLAY::CRenderer overlays;
};

CAVPlayerSubtitles::CAVPlayerSubtitles()
  : m_state(std::make_shared<State>()),
    m_renderer(std::make_unique<Renderer>())
{
}

CAVPlayerSubtitles::~CAVPlayerSubtitles() = default;

int CAVPlayerSubtitles::Add(const std::string& videoPath, const std::string& path)
{
  Track track{path, CUtil::GetExternalStreamDetailsFromFilename(videoPath, path)};
  std::unique_lock lock(m_state->mutex);
  m_state->tracks.emplace_back(std::move(track));
  return static_cast<int>(m_state->tracks.size()) - 1;
}

int CAVPlayerSubtitles::Count() const
{
  std::unique_lock lock(m_state->mutex);
  return static_cast<int>(m_state->tracks.size());
}

void CAVPlayerSubtitles::GetInfo(int index, SubtitleStreamInfo& info) const
{
  std::unique_lock lock(m_state->mutex);
  if (index < 0 || index >= static_cast<int>(m_state->tracks.size()))
    return;
  const ExternalStreamInfo& external = m_state->tracks[index].info;
  info.valid = true;
  info.isExternal = true;
  info.name = external.name;
  info.language = external.language;
  info.flags = static_cast<StreamFlags>(external.flag);
}

void CAVPlayerSubtitles::Select(int index)
{
  std::string path;
  unsigned int selection;
  {
    std::unique_lock lock(m_state->mutex);
    if (index >= static_cast<int>(m_state->tracks.size()))
      return;
    index = std::max(index, NONE);
    if (index == m_state->selected)
      return;
    m_state->selected = index;
    m_state->overlays.clear();
    m_state->changed = true;
    selection = ++m_state->selection;
    if (index < 0)
      return;
    path = m_state->tracks[index].path;
  }

  // The file may be on a network
  CServiceBroker::GetJobManager()->Submit(
      [state = m_state, path, selection]
      {
        Overlays overlays = Load(path);
        std::unique_lock lock(state->mutex);
        if (state->selection != selection)
          return;
        state->overlays = std::move(overlays);
        state->changed = true;
      });
}

int CAVPlayerSubtitles::Selected() const
{
  std::unique_lock lock(m_state->mutex);
  return std::max(m_state->selected, NONE);
}

void CAVPlayerSubtitles::SelectCues()
{
  std::unique_lock lock(m_state->mutex);
  if (m_state->selected == CUES)
    return;
  if (!m_state->cueOverlay && m_state->cues.Initialize())
    m_state->cueOverlay = m_state->cues.CreateOverlay();
  m_state->selected = CUES;
  m_state->overlays.clear();
  if (m_state->cueOverlay)
    m_state->overlays.emplace_back(m_state->cueOverlay);
  m_state->changed = true;
  ++m_state->selection;
}

void CAVPlayerSubtitles::Cue(double seconds, const std::string& text)
{
  std::unique_lock lock(m_state->mutex);
  if (!m_state->cueOverlay)
    return;
  const double pts = DVD_SEC_TO_TIME(seconds);
  if (m_state->cue != NO_SUBTITLE_ID)
    m_state->cues.ChangeSubtitleStopTime(m_state->cue, pts);
  m_state->cue = NO_SUBTITLE_ID;
  if (text.empty())
    return;
  std::string line = text;
  m_state->cue = m_state->cues.AddSubtitle(line, pts, pts + DVD_SEC_TO_TIME(CUE_SECONDS_MAX));
}

void CAVPlayerSubtitles::FlushCues()
{
  std::unique_lock lock(m_state->mutex);
  if (!m_state->cueOverlay)
    return;
  m_state->cues.FlushSubtitles();
  m_state->cue = NO_SUBTITLE_ID;
}

void CAVPlayerSubtitles::SetDelay(float seconds)
{
  std::unique_lock lock(m_state->mutex);
  m_state->delay = seconds;
}

float CAVPlayerSubtitles::GetDelay() const
{
  std::unique_lock lock(m_state->mutex);
  return m_state->delay;
}

void CAVPlayerSubtitles::SetVerticalPosition(int value, bool save)
{
  m_renderer->overlays.SetSubtitleVerticalPosition(value, save);
}

void CAVPlayerSubtitles::Render(double seconds, float videoWidth, float videoHeight)
{
  OVERLAY::CRenderer& renderer = m_renderer->overlays;
  Overlays overlays;
  double pts;
  {
    std::unique_lock lock(m_state->mutex);
    if (m_state->changed)
    {
      renderer.Flush();
      m_state->changed = false;
    }
    overlays = m_state->overlays;
    pts = DVD_SEC_TO_TIME(seconds + static_cast<double>(m_state->delay));
  }
  if (overlays.empty() || videoWidth <= 0 || videoHeight <= 0)
    return;

  renderer.Release(0);
  for (const auto& overlay : overlays)
  {
    if (overlay->iPTSStartTime <= pts &&
        (overlay->iPTSStopTime > pts || overlay->iPTSStopTime == 0))
      renderer.AddOverlay(overlay, pts, 0);
  }

  const CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect view(0, 0, static_cast<float>(context.GetWidth()), static_cast<float>(context.GetHeight()));
  // The system fits the video into the view, keeping its shape
  const float scale = std::min(view.Width() / videoWidth, view.Height() / videoHeight);
  const float width = videoWidth * scale;
  const float height = videoHeight * scale;
  const float left = (view.Width() - width) / 2;
  const float top = (view.Height() - height) / 2;
  CRect dest(left, top, left + width, top + height);
  CRect source(0, 0, videoWidth, videoHeight);
  renderer.SetVideoRect(source, dest, view);
  renderer.PrepareOverlays(0);
  renderer.Render(0);
}

void CAVPlayerSubtitles::Clear()
{
  {
    std::unique_lock lock(m_state->mutex);
    m_state->tracks.clear();
    m_state->overlays.clear();
    m_state->selected = NONE;
    ++m_state->selection;
    m_state->changed = false;
    if (m_state->cueOverlay)
      m_state->cues.FlushSubtitles();
    m_state->cue = NO_SUBTITLE_ID;
    m_state->delay = 0.0f;
  }
  m_renderer->overlays.Flush();
}
