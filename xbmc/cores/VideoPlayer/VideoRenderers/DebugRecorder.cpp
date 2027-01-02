/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugRecorder.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/File.h"
#include "jobs/JobManager.h"
#include "messaging/helpers/AppThreadHelper.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <mutex>
#include <string_view>
#include <utility>

using namespace KODI::DEBUG_FRAME_TIME;

namespace
{
constexpr auto DUMP_INTERVAL = std::chrono::minutes(1);

constexpr std::string_view COLUMNS =
    "t_ms,interval_ms,frame_ms,swap_ms,gui_ms,rm_ms,relock_ms,video_ms,subs_ms,overlay_ms,"
    "gather_ms,gather_player_ms,gather_frames_ms,gather_lines_ms,gather_second_ms,text_ms,"
    "layout_ms,graph_ms,graph_rects,graph_kb,cpu_graphic_ms,frames_graphic_ms,layer_ms,ran_ms,"
    "process_ms,framemove_ms,begin_render_ms,between_ran_ms,"
    "new_pic,pts,late_ms,skipped,late_frames,queued,missed_vblanks,clock_pct";

// Protocols Kodi can create files on, so the file can go next to the video. Others, e.g. http,
// plugins, PVR or archives, would fail or, like http, try to upload it. FTP and WebDAV don't tell
// when the file is opened that an upload is refused, so everything would be lost.
constexpr std::array<std::string_view, 6> WRITABLE_PROTOCOLS = {"",    "file", "special",
                                                                "smb", "nfs",  "sftp"};

double Ms(std::chrono::nanoseconds time)
{
  return std::chrono::duration<double, std::milli>(time).count();
}

std::string Stamp(const char* format)
{
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#if defined(TARGET_WINDOWS)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  std::array<char, 32> text{};
  const size_t length = std::strftime(text.data(), text.size(), format, &local);
  return std::string(text.data(), length);
}

//! Quote a value for CSV if it contains a separator or quote
std::string Quote(const std::string& value)
{
  if (value.find_first_of(",\"\n") == std::string::npos)
    return value;
  std::string quoted = "\"";
  for (const char c : value)
  {
    if (c == '"')
      quoted += '"';
    if (c != '\n')
      quoted += c;
  }
  return quoted + '"';
}
} // namespace

CDebugRecorder::CDebugRecorder() = default;

CDebugRecorder::~CDebugRecorder()
{
  Stop();
  // The player is destroyed on the application's thread, which must not wait for a slow share.
  // The job lets go of the writer itself, as jobs are deleted under the job manager's lock.
  if (const auto jobs = CServiceBroker::GetJobManager(); jobs && m_writer)
    jobs->Submit([writer = std::move(m_writer)]() mutable { writer.reset(); },
                 CJob::PRIORITY_DEDICATED);
}

bool CDebugRecorder::Start(const std::string& mediaPath, const std::vector<std::string>& header)
{
  if (m_recording)
    return true;

  if (m_session && mediaPath != m_mediaPath)
    Stop();

  const bool resumed = m_session;
  if (resumed)
  {
    m_current.entries.emplace_back("# resumed at " + Stamp("%H:%M:%S"));
  }
  else
  {
    m_mediaPath = mediaPath;
    const std::string stamp = Stamp("%Y-%m-%d_%H-%M-%S");
    const std::string mediaName = URIUtils::GetFileName(mediaPath);
    const std::string name = mediaName.empty() ? "playerdebug-" + stamp + ".csv"
                                               : mediaName + ".playerdebug-" + stamp + ".csv";

    m_current = {};
    const std::string protocol = CURL(mediaPath).GetProtocol();
    if (!mediaName.empty() &&
        std::ranges::find(WRITABLE_PROTOCOLS, StringUtils::ToLower(protocol)) !=
            WRITABLE_PROTOCOLS.end())
    {
      // Not GetDirectory(), which takes what follows a | in the name for options
      std::string folder;
      std::string file;
      URIUtils::Split(mediaPath, folder, file);
      m_current.target = URIUtils::AddFileToFolder(folder, name);
    }
    m_current.fallback = "special://temp/" + name;
    m_current.header = header;
    m_current.header.insert(m_current.header.begin(),
                            "player debug recording started " + Stamp("%Y-%m-%d %H:%M:%S"));
    m_current.start = std::chrono::steady_clock::now();
    m_session = true;
  }

  if (!m_writer)
    m_writer = std::make_shared<CWriter>();
  m_lastDump = std::chrono::steady_clock::now();
  KODI::DEBUG_FRAME_TIME::SetRecording(true);
  m_recording = true;
  return resumed;
}

void CDebugRecorder::Pause()
{
  if (!m_recording)
    return;
  Update();
  KODI::DEBUG_FRAME_TIME::SetRecording(false);
  m_recording = false;
  m_summary.Pause();
  m_current.entries.emplace_back("# paused at " + Stamp("%H:%M:%S"));
  Dump(false);
}

void CDebugRecorder::Stop()
{
  if (!m_session)
    return;
  if (m_recording)
  {
    Update();
    KODI::DEBUG_FRAME_TIME::SetRecording(false);
    m_recording = false;
  }
  m_current.entries.emplace_back("# stopped at " + Stamp("%H:%M:%S"));
  for (const std::string& line : m_summary.GetSummary())
  {
    CLog::Log(LOGINFO, "CDebugRecorder: {}", line);
    m_current.entries.emplace_back("# " + line);
  }
  m_summary.Reset();
  Dump(true);
  m_session = false;
  m_mediaPath.clear();
}

void CDebugRecorder::Update()
{
  if (!m_recording)
    return;
  for (FrameRecord& frame : KODI::DEBUG_FRAME_TIME::TakeRecorded())
    m_current.entries.emplace_back(frame);
  if (std::chrono::steady_clock::now() - m_lastDump >= DUMP_INTERVAL)
    Dump(false);
}

void CDebugRecorder::AddSecond(const std::vector<std::string>& values,
                               const CDebugSession::Second& second)
{
  if (!m_recording)
    return;
  m_summary.Add(second);
  for (const std::string& note : second.checkNotes)
  {
    CLog::Log(LOGINFO, "CDebugRecorder: self-check: {}", note);
    AddNote("self-check: " + note);
  }
  std::string row =
      StringUtils::Format("S,{:.1f}", Ms(std::chrono::steady_clock::now() - m_current.start));
  for (const std::string& value : values)
    row += "," + Quote(value);
  m_current.entries.emplace_back(std::move(row));
}

void CDebugRecorder::AddNote(const std::string& note)
{
  if (m_recording)
    m_current.entries.emplace_back("# " + note);
}

void CDebugRecorder::Dump(bool close)
{
  m_lastDump = std::chrono::steady_clock::now();
  std::vector<Entry> entries = std::exchange(m_current.entries, {});
  Batch batch = m_current;
  batch.entries = std::move(entries);
  batch.close = close;
  m_writer->Add(std::move(batch));
}

CDebugRecorder::CWriter::CWriter() : CThread("DebugRecorder")
{
  Create();
}

CDebugRecorder::CWriter::~CWriter()
{
  // The final batch is written by Process() before it returns
  StopThread(true);
}

void CDebugRecorder::CWriter::Add(Batch batch)
{
  {
    std::unique_lock lock(m_section);
    m_queue.push_back(std::move(batch));
  }
  m_wake.Set();
}

void CDebugRecorder::CWriter::Process()
{
  while (!m_bStop)
  {
    AbortableWait(m_wake);
    WriteQueued();
  }
  WriteQueued();
}

void CDebugRecorder::CWriter::WriteQueued()
{
  while (true)
  {
    Batch batch;
    {
      std::unique_lock lock(m_section);
      if (m_queue.empty())
        return;
      batch = std::move(m_queue.front());
      m_queue.pop_front();
    }

    if (m_file && batch.target + batch.fallback != m_openTarget)
    {
      m_file->Close();
      m_file.reset();
    }
    if (!m_file && batch.target + batch.fallback != m_openTarget)
    {
      if (!Open(batch))
      {
        CLog::Log(LOGERROR, "CDebugRecorder: can't write {} or {}, the recording is lost",
                  CURL::GetRedacted(batch.target), batch.fallback);
      }
      m_openTarget = batch.target + batch.fallback;
    }

    if (m_file && !batch.entries.empty())
    {
      const std::string text = Format(batch);
      // Ends a row that was cut off when the last write failed
      if (m_cutOff && WriteAll(*m_file, "\n# rows are missing, writing failed\n"))
        m_cutOff = false;
      if (m_cutOff || !WriteAll(*m_file, text))
      {
        CLog::Log(LOGWARNING, "CDebugRecorder: writing the recording failed");
        m_cutOff = true;
      }
      m_file->Flush();
    }

    if (batch.close)
    {
      if (m_file)
        m_file->Close();
      m_file.reset();
      m_openTarget.clear();
    }
  }
}

bool CDebugRecorder::CWriter::WriteAll(XFILE::CFile& file, std::string_view text)
{
  while (!text.empty())
  {
    // Can write less than asked for
    const ssize_t written = file.Write(text.data(), text.size());
    if (written <= 0)
      return false;
    text.remove_prefix(std::min(static_cast<size_t>(written), text.size()));
  }
  return true;
}

bool CDebugRecorder::CWriter::Open(const Batch& batch)
{
  for (const std::string& wanted : {batch.target, batch.fallback})
  {
    if (wanted.empty())
      continue;
    // The name only has seconds, e.g. for a short video that is repeated
    std::string path = wanted;
    for (int number = 2; XFILE::CFile::Exists(path, false); ++number)
      path = StringUtils::Format("{}-{}.csv", wanted.substr(0, wanted.size() - 4), number);
    auto file = std::make_unique<XFILE::CFile>();
    if (!file->OpenForWrite(path, true))
    {
      CLog::Log(LOGINFO, "CDebugRecorder: can't write {}", CURL::GetRedacted(path));
      continue;
    }

    std::string header;
    for (const std::string& line : batch.header)
      header += "# " + line + "\n";
    header += std::string(COLUMNS) + "\n";
    if (!WriteAll(*file, header))
    {
      CLog::Log(LOGINFO, "CDebugRecorder: can't write {}", CURL::GetRedacted(path));
      file->Close();
      XFILE::CFile::Delete(path);
      continue;
    }
    m_file = std::move(file);
    m_cutOff = false;
    CLog::Log(LOGINFO, "CDebugRecorder: recording to {}", CURL::GetRedacted(path));
    // Shown below the Record to file setting. Set on the application's thread, as an open settings
    // window updates its controls on the thread that sets a setting. The recorder can be gone by
    // then.
    KODI::MESSAGING::HELPERS::PostToAppThread(
        [shown = CURL::GetRedacted(path)]
        {
          CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
              "playerdebug.lastrecording", shown);
        });
    return true;
  }
  return false;
}

std::string CDebugRecorder::CWriter::Format(const Batch& batch)
{
  // Empty where a thread's CPU time isn't known
  const auto cpuMs = [](std::chrono::nanoseconds time)
  { return HAS_THREAD_CPU_TIME ? StringUtils::Format("{:.2f}", Ms(time)) : std::string(); };
  std::string text;
  text.reserve(batch.entries.size() * 160);
  for (const Entry& entry : batch.entries)
  {
    if (const auto* line = std::get_if<std::string>(&entry))
    {
      text += *line;
      text += '\n';
      continue;
    }

    const FrameRecord& f = std::get<FrameRecord>(entry);
    const auto graphics = f.graph + f.cpuGraphic + f.framesGraphic;
    // The GUI's own part, i.e. its windows and controls, without the render manager's
    const auto ownGui = std::max(f.gui - f.renderManager, std::chrono::nanoseconds(0));
    const auto ownText = std::max(f.overlay - f.gather - graphics, std::chrono::nanoseconds(0));
    text += StringUtils::Format(
        "{:.1f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},"
        "{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},"
        "{},{:.2f},{},{},{:.2f},{:.2f},{:.2f},{},"
        "{:.2f},{:.2f},{:.2f},{},"
        "{},{:.3f},{:.1f},{},{},{},{},{:.3f}\n",
        Ms(f.begin - batch.start), Ms(f.interval), Ms(f.work), Ms(f.swap), Ms(ownGui),
        Ms(f.renderManager), Ms(f.relock), Ms(f.video), Ms(f.subtitles), Ms(f.overlay),
        Ms(f.gather), Ms(f.gatherPlayer), Ms(f.gatherFrames), Ms(f.gatherLines), Ms(f.gatherSecond),
        Ms(ownText),
        f.layout.count() >= 0 ? StringUtils::Format("{:.2f}", Ms(f.layout)) : std::string(),
        Ms(f.graph), f.graphRects, f.graphBytes / 1024, Ms(f.cpuGraphic), Ms(f.framesGraphic),
        Ms(f.layer), cpuMs(f.cpu), Ms(f.process), Ms(f.frameMove), Ms(f.beginRender),
        cpuMs(f.betweenCpu), f.newPicture ? 1 : 0, f.pts, f.lateMs, f.skipped, f.lateFrames,
        f.queued, f.missedVblanks, f.clockSpeed);
  }
  return text;
}
