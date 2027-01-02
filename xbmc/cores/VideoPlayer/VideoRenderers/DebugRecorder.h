/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugFrameTime.h"
#include "DebugSession.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <chrono>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace XFILE
{
class CFile;
}

/*!
 * \brief Records every rendered frame and once a second the system state to a CSV file, while
 * the player debug overlay is shown, to find the cause of slow frames afterwards.
 *
 * The file goes next to the video, or to special://temp/ where that can't be written. The render
 * thread only collects compact entries. A thread of its own formats and writes them once a
 * minute, when the overlay is closed and when playback stops, so neither the render thread nor
 * closing the player waits for the disk or the network.
 *
 * All functions except the destructor must be called from the render thread.
 */
class CDebugRecorder
{
public:
  CDebugRecorder();
  ~CDebugRecorder();

  /*!
   * \brief Start recording, or continue in the same file if this file was recorded before in this
   * playback.
   * \param mediaPath the video being played, the file is written next to it
   * \param header lines written once at the top of the file, without the leading "# "
   * \return whether it goes on in the same file, without the header
   */
  bool Start(const std::string& mediaPath, const std::vector<std::string>& header);
  //! Write what was recorded and wait for Start(), e.g. when the overlay is closed
  void Pause();
  //! Write what was recorded and close the file, e.g. when playback stopped
  void Stop();
  bool IsRecording() const { return m_recording; }
  //! Collect the frames recorded since the last call, and write once a minute
  void Update();
  //! Once a second: values as "name=value", written as one row
  //! second: the same for the summary, which is written when the file is closed
  void AddSecond(const std::vector<std::string>& values, const CDebugSession::Second& second);
  //! A line of its own, e.g. when a setting changed
  void AddNote(const std::string& note);

private:
  using Entry = std::variant<KODI::DEBUG_FRAME_TIME::FrameRecord, std::string>;
  //! What the render thread hands to the writer
  struct Batch
  {
    std::string target; //!< the file next to the video, empty if it can't be written there
    std::string fallback; //!< in special://temp/
    std::vector<std::string> header;
    std::chrono::steady_clock::time_point start; //!< of the recording, t_ms is counted from here
    std::vector<Entry> entries;
    bool close{false};
  };

  //! Formats and writes the batches on a thread of its own. Destroying it waits for the last one.
  class CWriter : private CThread
  {
  public:
    CWriter();
    ~CWriter() override;
    void Add(Batch batch);

  private:
    void Process() override;
    void WriteQueued();
    //! Open the target or the fallback, and write the header
    bool Open(const Batch& batch);
    static bool WriteAll(XFILE::CFile& file, std::string_view text);
    static std::string Format(const Batch& batch);

    CCriticalSection m_section;
    CEvent m_wake;
    std::deque<Batch> m_queue; //!< guarded by m_section

    // Writer thread
    std::unique_ptr<XFILE::CFile> m_file;
    bool m_cutOff{false}; //!< the last write failed, maybe within a row
    //! The session the open file belongs to, also kept when opening failed, so it is tried once
    std::string m_openTarget;
  };

  //! Hand the collected entries to the writer
  void Dump(bool close);

  bool m_recording{false};
  bool m_session{false}; //!< a file was started in this playback and not closed yet
  std::string m_mediaPath;
  Batch m_current;
  CDebugSession m_summary;
  std::chrono::steady_clock::time_point m_lastDump;
  std::shared_ptr<CWriter> m_writer; //!< created with the first recording
};
