/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "jobs/JobQueue.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class CFolderListings;
class CThread;
class CVideoDatabase;

namespace KODI::VIDEO
{
//! \brief A file of the library whose streams are unknown, to be probed in the background
struct StreamsToRead
{
  //! The file probed, under which the library holds its videos
  std::string file;
  //! The season and episode of the file's last episode, by which its external subtitles are looked
  //! for as when the scan probes it, else -1
  int season{-1};
  int episode{-1};
  //! The library source holding the file, else its folder, looked at once a run for whether it can
  //! be reached
  std::string source;
};

/*!
 \brief The streams of the videos a scan adds, which it reads by probing their files as it adds
 them, unless videolibrary/extractstreamdetailsafterscrape says to read them once it is done
 (CStreamsAfterScan). Streams an nfo gives, or a bluray's playlist, are written as the scan adds the
 video either way.

 One belongs to a scan, and lives as long as it does.
 */
class CVideoInfoScannerStreams
{
public:
  //! \brief Whether the scan leaves the probes to once it is done. Only a scan does, not a refresh.
  void ReadAfterScan(bool afterScan) { m_afterScan = afterScan; }
  bool ReadsAfterScan() const { return m_afterScan; }

private:
  bool m_afterScan{false};
};

/*!
 \brief The library the reads of one run write to: that of the profile loaded as the run began, for as
 long as it is loaded, until the run is ended. A read yet to open it as the run is ended writes
 nothing, as Kodi may be logging off to load another profile. One that has it open already isn't
 waited for, as its write may wait for another connection's transaction, as a clean's, for minutes:
 it opened the library while the run's profile was loaded, so it writes into that profile's.
 */
class CStreamsLibrary
{
public:
  CStreamsLibrary();
  CStreamsLibrary(const CStreamsLibrary&) = delete;
  CStreamsLibrary& operator=(const CStreamsLibrary&) = delete;

  /*!
   \brief Run \p use with the library open, unless the run is ended or another profile is loaded
   \return what \p use returns, else false
   */
  bool Use(const std::function<bool(CVideoDatabase&)>& use);
  //! \brief Have no read write to the library from now on but one that has it open already
  void End();
  //! \brief Whether the profile loaded is the one the run began with
  bool OfTheProfileLoaded() const;

private:
  std::atomic<bool> m_ended{false};
  const int m_profile;
};

/*!
 \brief Reads the streams of the library's files that have none, in the background, and writes them
 to the library as a scan would have. The library itself says what is left to read, so what a scan
 left, and what Kodi exiting, logging off or a stopped scan left unread, is read the next time
 (ReadLibrary()).

 It reads where videolibrary/extractstreamdetailsafterscrape and "Extract video information from
 files" both say to. A file is queued once no scan runs. The reads go alongside the images queued to
 the texture cache, the scans' own among them, not after them: an image mostly waits on the internet
 and a read on the video's source, so neither holds the other back, and the one read at a time
 leaves the texture cache its own share of the jobs run at once. Each file is a job of its own, one
 at a time, at the priority playback pauses, so that no other starts while a video plays.

 Only the files a scan would probe are read (CDVDFileInfo::CanExtract()): not those of discs, disc
 images, plugins or the internet. The files of a source that can't be reached are left to the next
 time, once the first of them finds it so.

 The reads of a run write only to the library of the profile they were listed from
 (CStreamsLibrary). Streams another writer stored while a file was being probed, as a refresh from an
 nfo giving them does, are kept.
 */
class CStreamsAfterScan
{
public:
  static CStreamsAfterScan& GetInstance();
  ~CStreamsAfterScan();
  CStreamsAfterScan(const CStreamsAfterScan&) = delete;
  CStreamsAfterScan& operator=(const CStreamsAfterScan&) = delete;

  /*!
   \brief Have the files of the library whose streams are unknown read in the background, once no
   scan runs. Called once a scan is done, and as Kodi starts, a profile is loaded or the system
   resumes. Where files are being read already, the library is looked at again once they are.
   */
  void ReadLibrary();
  /*!
   \brief Read no more, dropping the files listed, and wait for the reads to be let go of. A read
   yet to open the library as this ends the run writes nothing (CStreamsLibrary).
   */
  void Stop();

  //! \brief The files listed and not yet handed to the job manager
  size_t Pending() const;
  //! \brief Whether a file's job is with the job manager, waiting for its turn or running
  bool IsReading() const;
  //! \brief Whether every file listed has been read, or dropped, and the library isn't to be looked
  //! at again
  bool IsIdle() const;
  //! \brief The files the last run left unread, as their source couldn't be reached
  size_t LeftUnreachable() const;

  /*!
   \brief The files of the library whose streams are unknown and that a scan would probe, by path,
   each with its source
   \param stopping asked before each file, as telling whether one can be probed may wait on a name
   server for its host. None is returned once it is true.
   */
  static std::vector<StreamsToRead> FilesToRead(CVideoDatabase& database,
                                                const std::function<bool()>& stopping = {});

  /*!
   \brief Probe a video's file, unless its streams are known already, and write its streams to the
   library, as the scan adding the video would have, unless another writer stored some meanwhile
   \param listings the folders listed for subtitles, kept from one file to the next
   \param library the library of the run the read belongs to, else that of the profile loaded
   \return whether streams were written
   */
  static bool Read(const StreamsToRead& file,
                   CFolderListings* listings = nullptr,
                   CStreamsLibrary* library = nullptr);

private:
  CStreamsAfterScan() = default;

  //! \brief Lists the files to read and hands them to the job manager one at a time, each once it
  //! may be read
  void Feed();
  //! \brief List the files of the library left to read, after any listed already \return how many
  //! were listed
  size_t List();
  //! \brief Wait for no scan to run \return false to read no more
  bool WaitForTurn();
  //! \brief Wait for the file handed to the job manager to be read \return false to read no more
  bool WaitForRead();
  bool Stopping() const;

  mutable std::mutex m_lock;
  std::condition_variable m_changed;
  //! In the order listed
  std::deque<StreamsToRead> m_files;
  //! Whether the library is to be looked at again once the files listed are read
  bool m_listAgain{false};
  bool m_stop{false};
  //! Whether the feeder is listing and handing files to the job manager, until it has none left
  bool m_feeding{false};
  size_t m_leftUnreachable{0};
  std::unique_ptr<CThread> m_feeder;
  //! The library the feeder's reads write to, ended by Stop()
  std::shared_ptr<CStreamsLibrary> m_library;
  //! The reads, at the priority playback pauses
  CJobQueue m_reads{false, 1, CJob::PRIORITY_LOW_PAUSABLE};
};
} // namespace KODI::VIDEO
