/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScannerStreams.h"

#include "FileItem.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "filesystem/Directory.h"
#include "filesystem/IDirectory.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "profiles/ProfileManager.h"
#include "scan/ScanLookups.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Thread.h"
#include "utils/StreamDetails.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoScannerLookups.h"
#include "video/VideoInfoTag.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <utility>

namespace KODI::VIDEO
{
namespace
{
//! How long the feeder waits before it looks again at what holds the reads back
constexpr std::chrono::milliseconds WAIT{500};

//! The thread listing the files and handing them to the job manager, for as long as it has files
class CFeeder : public CThread
{
public:
  explicit CFeeder(std::function<void()> work)
    : CThread("StreamsAfterScan"),
      m_work(std::move(work))
  {
    Create();
  }
  ~CFeeder() override { StopThread(); }

protected:
  void Process() override { m_work(); }

private:
  const std::function<void()> m_work;
};

//! The profile loaded, by its id, else -1
int CurrentProfile()
{
  const auto component{CServiceBroker::GetSettingsComponent()};
  const auto profiles{component ? component->GetProfileManager() : nullptr};
  return profiles ? profiles->GetCurrentProfileId() : -1;
}

//! What the reads of one feeder share, as one may outlive it once it is stopped
class CRun
{
public:
  //! The library the reads write to
  const std::shared_ptr<CStreamsLibrary> library{std::make_shared<CStreamsLibrary>()};
  //! The folders listed for subtitles, kept from one file to the next
  CFolderListings listings;
  std::atomic<size_t> written{0};
  std::atomic<size_t> unreachable{0};

  /*!
   \brief Whether a file's source can be reached, looked at for the first of its files only. Asked
   by the read, rather than the feeder, so that a source that is slow to answer holds back no more
   than a job, which Stop() doesn't wait for.
   */
  bool Reachable(const std::string& source)
  {
    {
      std::unique_lock lock(m_lock);
      if (const auto known{m_sources.find(source)}; known != m_sources.end())
        return known->second;
    }
    const bool reachable{XFILE::CDirectory::Exists(source, false)};
    if (!reachable)
      CLog::Log(LOGINFO,
                "VideoInfoScanner: The streams of the files in {} are left unread, as it can't be "
                "reached",
                CURL::GetRedacted(source));
    std::unique_lock lock(m_lock);
    m_sources.emplace(source, reachable);
    return reachable;
  }

  //! \brief Whether a file's source was found not to be reachable already
  bool KnownUnreachable(const std::string& source) const
  {
    std::unique_lock lock(m_lock);
    const auto known{m_sources.find(source)};
    return known != m_sources.end() && !known->second;
  }

  /*!
   \brief A listing of the library begins: each source is looked at again, as it may be back by
   then, as is each folder for subtitles, as a scan done meanwhile may have added some, and only
   the files this listing leaves unread are counted, as it lists those the last left
   */
  void NewListing()
  {
    // Every folder's path begins with the empty one
    listings.Forget("");
    std::unique_lock lock(m_lock);
    m_sources.clear();
    unreachable = 0;
  }

private:
  mutable std::mutex m_lock;
  std::map<std::string, bool, std::less<>> m_sources;
};

//! Whether the library's files without streams are read in the background: where the scans leave
//! the probes to once they are done, and a video's file is to be probed at all
bool Wanted()
{
  const auto component{CServiceBroker::GetSettingsComponent()};
  return component &&
         component->GetAdvancedSettings()->m_bVideoLibraryExtractStreamDetailsAfterScrape &&
         component->GetSettings()->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS);
}

//! The video as the scan had it, as far as the probe and the search for its subtitles read it
CFileItem ItemToRead(const StreamsToRead& file)
{
  CFileItem item{file.file, false};
  CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  tag.m_strFileNameAndPath = file.file;
  tag.m_iSeason = file.season;
  tag.m_iEpisode = file.episode;
  return item;
}

//! The folder a video's external subtitles are looked for in
std::string SubtitleFolder(const StreamsToRead& file)
{
  std::string folder;
  std::string name;
  CUtil::GetVideoBasePathAndFileName(ItemToRead(file).GetSubtitleAnchorPath(), folder, name);
  return folder;
}

//! Have the library shown again, as the library's queue does once its jobs are done
void Refresh()
{
  CUtil::DeleteVideoDatabaseDirectoryCache();
  CGUIComponent* gui{CServiceBroker::GetGUI()};
  if (gui)
  {
    CGUIMessage message(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
    gui->GetWindowManager().SendThreadMessage(message);
  }
  if (const auto announcements{CServiceBroker::GetAnnouncementManager()})
    announcements->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::Refresh{}});
}
} // namespace

CStreamsLibrary::CStreamsLibrary() : m_profile(CurrentProfile())
{
}

bool CStreamsLibrary::Use(const std::function<bool(CVideoDatabase&)>& use)
{
  if (m_ended || !OfTheProfileLoaded())
    return false;
  CVideoDatabase database;
  // The profile's id changes no later than the folder its library is in, so a library opened with
  // the same profile loaded after as before is the run's
  if (!database.Open() || m_ended || !OfTheProfileLoaded())
    return false;
  return use(database);
}

void CStreamsLibrary::End()
{
  m_ended = true;
}

bool CStreamsLibrary::OfTheProfileLoaded() const
{
  return CurrentProfile() == m_profile;
}

CStreamsAfterScan& CStreamsAfterScan::GetInstance()
{
  static CStreamsAfterScan instance;
  return instance;
}

CStreamsAfterScan::~CStreamsAfterScan()
{
  // Kodi stopped the reads as it exited (CVideoLibraryQueue::CancelAllJobs()), so all that is left
  // is a feeder that may still be giving up
  {
    std::unique_lock lock(m_lock);
    m_stop = true;
  }
  m_changed.notify_all();
  m_feeder.reset();
}

void CStreamsAfterScan::ReadLibrary()
{
  if (!Wanted())
    return;

  // The feeder that ran out of files before is let go of once the lock is, after this one is made
  std::unique_ptr<CThread> finished;
  std::unique_lock lock(m_lock);
  // Being stopped, or Kodi exiting
  const auto jobManager{CServiceBroker::GetJobManager()};
  if (m_stop || !jobManager || !jobManager->IsRunning())
    return;

  m_listAgain = true;
  if (m_feeding)
    return;

  finished = std::move(m_feeder);
  m_feeding = true;
  m_feeder = std::make_unique<CFeeder>([this] { Feed(); });
}

void CStreamsAfterScan::Stop()
{
  std::unique_ptr<CThread> feeder;
  std::shared_ptr<CStreamsLibrary> library;
  {
    std::unique_lock lock(m_lock);
    if (!m_files.empty())
      CLog::Log(LOGINFO, "VideoInfoScanner: The streams of {} files are left unread for now",
                m_files.size());
    m_files.clear();
    m_listAgain = false;
    // No file is handed to the job manager from now on
    m_stop = true;
    feeder = std::move(m_feeder);
    library = std::move(m_library);
  }
  m_changed.notify_all();

  // A read still probing writes nothing, as Kodi may be logging off. One writing, into the library
  // it was listed from, isn't waited for, as its write may wait minutes for another connection's
  // transaction, nor one waiting on its source: the job manager doesn't wait for either
  if (library)
    library->End();
  m_reads.CancelJobs();
  feeder.reset();

  std::unique_lock lock(m_lock);
  m_stop = false;
}

size_t CStreamsAfterScan::Pending() const
{
  std::unique_lock lock(m_lock);
  return m_files.size();
}

bool CStreamsAfterScan::IsReading() const
{
  return m_reads.IsProcessing();
}

bool CStreamsAfterScan::IsIdle() const
{
  std::unique_lock lock(m_lock);
  return !m_feeding;
}

size_t CStreamsAfterScan::LeftUnreachable() const
{
  std::unique_lock lock(m_lock);
  return m_leftUnreachable;
}

bool CStreamsAfterScan::Stopping() const
{
  std::unique_lock lock(m_lock);
  return m_stop;
}

std::vector<StreamsToRead> CStreamsAfterScan::FilesToRead(
    CVideoDatabase& database, const std::function<bool()>& stopping /* = {} */)
{
  std::vector<StreamsToRead> unknown;
  if (!database.GetFilesWithoutStreamDetails(unknown))
    return {};

  std::vector<StreamsToRead> files;
  files.reserve(unknown.size());
  // The files of a folder come one after the other, so its source is looked up once
  std::string folder;
  std::string source;
  for (StreamsToRead& file : unknown)
  {
    if (stopping && stopping())
      return {};
    // As a scan would probe it: not a disc's, a disc image's, a plugin's or the internet's
    if (!CDVDFileInfo::CanExtract(CFileItem{file.file, false}))
      continue;

    std::string fileFolder{URIUtils::GetDirectory(
        URIUtils::IsStack(file.file) ? XFILE::CStackDirectory::GetFirstStackedFile(file.file)
                                     : file.file)};
    if (fileFolder != folder)
    {
      folder = std::move(fileFolder);
      if (!database.GetSourcePath(folder, source))
        source = folder;
    }
    file.source = source;
    files.push_back(std::move(file));
  }
  return files;
}

size_t CStreamsAfterScan::List()
{
  std::vector<StreamsToRead> files;
  {
    CVideoDatabase database;
    // By the settings of the profile whose library it is, as another profile loaded without logging
    // off has its own, which are loaded before its library can be opened
    if (!database.Open() || !Wanted())
      return 0;
    files = FilesToRead(database, [this] { return Stopping(); });
  }
  if (files.empty())
    return 0;

  std::unique_lock lock(m_lock);
  if (m_stop)
    return 0;
  CLog::Log(LOGINFO, "VideoInfoScanner: Reading the streams of {} files in the background",
            files.size());
  const size_t listed{files.size()};
  m_files.insert(m_files.end(), std::make_move_iterator(files.begin()),
                 std::make_move_iterator(files.end()));
  return listed;
}

bool CStreamsAfterScan::WaitForTurn()
{
  while (!Stopping())
  {
    // Kodi is exiting
    const auto jobManager{CServiceBroker::GetJobManager()};
    if (!jobManager || !jobManager->IsRunning())
      return false;

    // After the scans, but alongside the images queued: those wait on the internet, the reads on
    // the videos' source
    if (!SCAN::CScanProbes::Scanning())
      return true;

    std::unique_lock lock(m_lock);
    m_changed.wait_for(lock, WAIT, [this] { return m_stop; });
  }
  return false;
}

bool CStreamsAfterScan::WaitForRead()
{
  // A read waits while playback pauses its priority. Stop() cancels it, which ends the wait.
  while (!m_reads.WaitForCompletion(WAIT))
  {
    if (Stopping())
      return false;
  }
  return true;
}

void CStreamsAfterScan::Feed()
{
  const auto start{std::chrono::steady_clock::now()};
  // Shared with the reads, as one may outlive the feeder once it is stopped
  auto run{std::make_shared<CRun>()};
  {
    std::unique_lock lock(m_lock);
    m_library = run->library;
  }
  std::string folder;
  size_t listed{0};
  size_t handed{0};
  bool done{false};

  // Listed once no scan runs, so that what the last scan added is among the files
  while (WaitForTurn())
  {
    // Another profile loaded, without logging off, which would have stopped the reads: the files
    // listed from the last one's library are dropped, and the new one's library listed
    if (!run->library->OfTheProfileLoaded())
    {
      run->library->End();
      auto next{std::make_shared<CRun>()};
      std::unique_lock lock(m_lock);
      if (m_stop)
        break;
      m_files.clear();
      m_listAgain = true;
      run = std::move(next);
      m_library = run->library;
      folder.clear();
      continue;
    }

    StreamsToRead file;
    bool list{false};
    {
      std::unique_lock lock(m_lock);
      if (m_files.empty())
      {
        if (!m_listAgain)
        {
          // Asked for from now on, the library is looked at by a feeder of its own
          m_feeding = false;
          m_leftUnreachable = run->unreachable;
          done = true;
          break;
        }
        m_listAgain = false;
        list = true;
      }
      else
      {
        file = std::move(m_files.front());
        m_files.pop_front();
      }
    }

    if (list)
    {
      run->NewListing();
      listed += List();
      continue;
    }

    // Left to the next time, as the first of the source's files found it can't be reached
    if (run->KnownUnreachable(file.source))
    {
      ++run->unreachable;
      continue;
    }

    // What was listed of a folder for subtitles is let go of once its files are read, as they are
    // read one folder after the other
    if (std::string subtitleFolder{SubtitleFolder(file)}; subtitleFolder != folder)
    {
      if (!folder.empty())
        run->listings.Forget(folder);
      folder = std::move(subtitleFolder);
    }

    // One file at a time, each a job, so that no other starts while a video plays. Handed over
    // unless stopped, so that Stop() cancels each job it may run.
    {
      std::unique_lock lock(m_lock);
      if (m_stop)
        break;
      m_reads.Submit(
          [file = std::move(file), run]
          {
            if (!run->Reachable(file.source))
              ++run->unreachable;
            else if (Read(file, &run->listings, run->library.get()))
              ++run->written;
          });
    }
    ++handed;
    if (!WaitForRead())
      break;
  }

  if (!done)
  {
    std::unique_lock lock(m_lock);
    m_feeding = false;
    m_leftUnreachable = run->unreachable;
  }

  if (listed == 0)
    return;

  const auto took{std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start)};
  CLog::Log(LOGINFO,
            "VideoInfoScanner: {} the streams of {} files, {} of them written, {} left as their "
            "source can't be reached, in {} ms",
            done ? "Read" : "Stopped reading", handed, run->written.load(), run->unreachable.load(),
            took.count());

  if (done && run->written > 0)
    Refresh();
}

bool CStreamsAfterScan::Read(const StreamsToRead& file,
                             CFolderListings* listings /* = nullptr */,
                             CStreamsLibrary* library /* = nullptr */)
{
  // As the scan would have, unless the user no longer wants a video's file probed
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS))
    return false;

  CStreamsLibrary profileLoaded;
  CStreamsLibrary& written{library ? *library : profileLoaded};

  // Read meanwhile, as the thumb loader reads those of a video it shows
  bool known{false};
  if (!written.Use(
          [&file, &known](CVideoDatabase& database)
          {
            CStreamDetails stored;
            known = database.GetStreamDetails(file.file, stored);
            return true;
          }))
    return false;
  if (known)
  {
    CLog::LogF(LOGDEBUG, "Filestream details of video file {} already read",
               CURL::GetRedacted(file.file));
    return false;
  }

  CFileItem item{ItemToRead(file)};
  {
    // After the probes of a scan running meanwhile, whose videos it needs sooner
    const SCAN::CScanLookups::CPlace last{std::numeric_limits<size_t>::max() - 1};
    CScanProbe::GetFileStreamDetails(&item, XFILE::DIR_FLAG_DEFAULTS, nullptr, listings);
  }

  // A file whose own streams can't be read may still have external subtitles, which are written
  const CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  if (!tag.HasStreamDetails())
  {
    CLog::LogF(LOGDEBUG, "No filestream details extracted from video file {}",
               CURL::GetRedacted(file.file));
    return false;
  }

  int idFile{-1};
  bool stored{false};
  if (!written.Use(
          [&item, &tag, &idFile, &stored](CVideoDatabase& database)
          {
            idFile = database.GetFileId(item);
            // Unless written meanwhile, as a refresh from an nfo giving them writes them
            stored = idFile >= 0 &&
                     database.SetStreamDetailsForFileIdWithoutAny(tag.m_streamDetails, idFile);
            return true;
          }))
    return false;

  // Gone from the library meanwhile, as a clean removes it
  if (idFile < 0)
    return false;
  if (!stored)
  {
    CLog::LogF(LOGDEBUG,
               "Filestream details of video file {} not written, as it has some or has gone",
               CURL::GetRedacted(file.file));
    return false;
  }
  CLog::LogF(LOGDEBUG, "Extracted filestream details from video file {}",
             CURL::GetRedacted(file.file));
  return true;
}
} // namespace KODI::VIDEO
