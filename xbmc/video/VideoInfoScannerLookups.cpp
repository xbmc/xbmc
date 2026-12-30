/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScannerLookups.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "filesystem/IFileTypes.h"
#include "filesystem/StackDirectory.h"
#include "filesystem/WaitForServer.h"
#include "interfaces/generic/ScriptRunner.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "threads/Thread.h"
#include "utils/MemUtils.h"
#include "utils/StreamDetails.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/Episode.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"

#ifdef HAVE_LIBBLURAY
#include "filesystem/BlurayDiscCache.h"
#endif

#if defined(TARGET_POSIX) && defined(HAS_FILESYSTEM_SMB)
#include "filesystem/SpecialProtocol.h"

#include "platform/posix/filesystem/SMBFile.h"
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{
namespace
{
//! A thread of a scan, at the lowest priority, as CJobManager runs the scan's own
class CScanThread : public CThread
{
public:
  CScanThread(const char* name, std::function<void()> work) : CThread(name), m_work(std::move(work))
  {
    Create();
  }
  ~CScanThread() override { StopThread(); }

protected:
  void Process() override
  {
    SetPriority(ThreadPriority::LOWEST);
    std::optional<XFILE::CWaitForServer> wait;
    if (m_waitForServer)
      wait.emplace();
    m_work();
  }

private:
  const std::function<void()> m_work;
  //! As the thread making it does: a library job waits for a server that doesn't answer, as it takes
  //! a file or folder it can't find for gone, and a scan does what its threads find
  const bool m_waitForServer{XFILE::CWaitForServer::IsActive()};
};

//! The stop flag of the scan whose video the thread looks up, for as long as it does
thread_local const std::atomic<bool>* lookUpStop{nullptr};

//! A look-up of a run, on the calling thread, for as long as it lives
class CLookingUp
{
public:
  explicit CLookingUp(const std::atomic<bool>& stop) : m_previous(std::exchange(lookUpStop, &stop))
  {
  }
  ~CLookingUp() { lookUpStop = m_previous; }
  CLookingUp(const CLookingUp&) = delete;
  CLookingUp& operator=(const CLookingUp&) = delete;

private:
  const std::atomic<bool>* const m_previous;
};

//! Reads a disc, keeping what the read caches of it for as long as what is returned lives
std::shared_ptr<void> ReadKeepingWhatIsCached(const std::function<void()>& read)
{
#ifdef HAVE_LIBBLURAY
  auto keep{std::make_shared<XFILE::CBlurayDiscKeep>()};
  const XFILE::CBlurayDiscKeep::CCollect collect{*keep};
  read();
  return keep;
#else
  read();
  return nullptr;
#endif
}
} // namespace

void CVideoLookups::Run(size_t count,
                        size_t workers,
                        const std::function<void(size_t)>& lookUp,
                        const std::function<bool(size_t)>& handBack,
                        const std::atomic<bool>& stop,
                        size_t window /* = 0 */,
                        const std::function<bool()>& beforeWaiting /* = {} */)
{
  CRun run{std::min(workers, count), stop, window};
  run.Add(count, [&lookUp](size_t i, size_t) { lookUp(i); });
  run.HandBack(count, handBack, beforeWaiting);
}

CVideoLookups::CRun::CRun(size_t workers, const std::atomic<bool>& stop, size_t window /* = 0 */)
  : m_workers(workers),
    m_stop(stop),
    m_window(window > 0 ? window : workers * 8)
{
  // With one, each video is looked up on the calling thread as it is handed back
  if (m_workers <= 1)
    return;

  try
  {
    m_threads.reserve(m_workers);
    for (size_t worker = 0; worker < m_workers; ++worker)
      m_threads.push_back(std::make_unique<CScanThread>("VideoLookUp", [this] { Work(); }));
  }
  catch (...)
  {
    // A thread that can't be made ends those that were
    End();
    throw;
  }
}

CVideoLookups::CRun::~CRun()
{
  End();
}

size_t CVideoLookups::CRun::Add(size_t count, std::function<void(size_t, size_t)> lookUp)
{
  size_t first;
  {
    std::unique_lock guard(m_lock);
    first = m_done.size();
    if (count == 0)
      return first;
    m_additions.push_back({.first = first, .lookUp = std::move(lookUp)});
    m_done.resize(first + count, 0);
  }
  m_changed.notify_all();
  return first;
}

bool CVideoLookups::CRun::HandBack(size_t end,
                                   const std::function<bool(size_t)>& handBack,
                                   const std::function<bool()>& beforeWaiting /* = {} */)
{
  if (m_workers <= 1)
  {
    for (; m_handedBack < std::min(end, m_done.size()); ++m_handedBack)
    {
      // The look-up keeps this thread waiting
      if (m_ended || m_stop || (beforeWaiting && !beforeWaiting()))
      {
        End();
        return false;
      }
      LookUp(m_handedBack);
      if (!handBack(m_handedBack))
      {
        End();
        return false;
      }
    }
    return !m_ended;
  }

  try
  {
    while (true)
    {
      size_t index;
      bool lookedUp{false};
      {
        std::unique_lock guard(m_lock);
        if (m_ended)
          return false;
        if (m_handedBack >= std::min(end, m_done.size()))
          return true;
        index = m_handedBack;
        // A video not yet looked up when the scan stopped is never looked up. The stop flag is
        // set without waking anyone, so it is looked at again now and then.
        const auto ready{[this, index] { return m_done[index] || (m_stop && index >= m_next); }};
        bool goOn{true};
        if (beforeWaiting && !ready())
        {
          guard.unlock();
          goOn = beforeWaiting();
          guard.lock();
        }
        if (goOn)
        {
          const auto waiting{CScanStats::Clock::now()};
          while (!m_changed.wait_for(guard, std::chrono::milliseconds(100), ready))
            ;
          lookedUp = m_done[index];
          if (m_stats)
            m_stats->AddLookUpWait(CScanStats::Clock::now() - waiting);
        }
      }
      if (!lookedUp || !handBack(index))
      {
        // End() waits for the look-ups in flight
        if (beforeWaiting)
          beforeWaiting();
        End();
        return false;
      }

      {
        std::unique_lock guard(m_lock);
        ++m_handedBack;
      }
      m_changed.notify_all();
    }
  }
  catch (...)
  {
    End();
    throw;
  }
}

void CVideoLookups::CRun::Work()
{
  while (true)
  {
    size_t index;
    {
      std::unique_lock guard(m_lock);
      m_changed.wait(guard,
                     [this]
                     {
                       return m_ended || m_stop ||
                              (m_next < m_done.size() && m_next < m_handedBack + m_window);
                     });
      if (m_ended || m_stop)
      {
        // The calling thread may be waiting for a video no one is to look up
        guard.unlock();
        m_changed.notify_all();
        return;
      }
      index = m_next++;
    }

    LookUp(index);

    {
      std::unique_lock guard(m_lock);
      m_done[index] = 1;
    }
    m_changed.notify_all();
  }
}

void CVideoLookups::CRun::LookUp(size_t index)
{
  const Addition* added;
  {
    std::unique_lock guard(m_lock);
    added = &*std::prev(std::ranges::upper_bound(m_additions, index, {}, &Addition::first));
  }

  // A video whose look-up throws is still handed back
  try
  {
    const CScriptRunner::CAbandonWhen abandonOnStop{m_stop};
    const CLookingUp lookingUp{m_stop};
    const CScanStats::CScope stats{m_stats};
    added->lookUp(index - added->first, index);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Looking up video {} failed", index + 1);
  }
}

void CVideoLookups::CRun::End()
{
  {
    std::unique_lock guard(m_lock);
    m_ended = true;
  }
  m_changed.notify_all();
  m_threads.clear();
}

namespace
{
//! The place in its run, from 1, of the video the thread looks up, or 0 for the video being added
//! (CVideoLookups::CPlace)
thread_local size_t lookUpPlace{0};
} // namespace

CVideoLookups::CPlace::CPlace(size_t place) : m_previous(std::exchange(lookUpPlace, place + 1))
{
}

CVideoLookups::CPlace::~CPlace()
{
  lookUpPlace = m_previous;
}

size_t CVideoLookups::Place()
{
  return lookUpPlace;
}

namespace
{
/*!
 \brief The turns of the scan's probes to read a server that takes a few calls at once: as many as
 the server's SMB client has connections to it, which take one call at a time each
 */
class CServerTurns
{
public:
  //! \brief A turn, held for as long as it lives, unless the thread's look-up stopped while it waited
  class CTurn
  {
  public:
    CTurn(CServerTurns& turns, std::string server, size_t atOnce, size_t place)
      : m_turns(turns),
        m_server(std::move(server)),
        m_taken(m_turns.Take(m_server, atOnce, place))
    {
    }
    ~CTurn()
    {
      if (m_taken)
        m_turns.Give(m_server);
    }
    CTurn(const CTurn&) = delete;
    CTurn& operator=(const CTurn&) = delete;

    bool Taken() const { return m_taken; }

  private:
    CServerTurns& m_turns;
    const std::string m_server;
    const bool m_taken;
  };

  size_t Waiting()
  {
    std::unique_lock lock(m_lock);
    size_t waiting{0};
    for (const auto& [server, places] : m_waiting)
      waiting += places.size();
    return waiting;
  }

private:
  bool Take(const std::string& server, size_t atOnce, size_t place)
  {
    std::unique_lock lock(m_lock);
    std::multiset<size_t>& waiting{m_waiting[server]};
    const auto mine{waiting.insert(place)};
    // As for a probe's slot, the probe needed soonest goes first, only a look-up gives up, and its
    // stop flag is set without waking anyone, so it is looked at again now and then
    bool taken{true};
    while (m_reading[server] >= atOnce || place > *waiting.begin())
    {
      if (lookUpStop && *lookUpStop)
      {
        taken = false;
        break;
      }
      m_freed.wait_for(lock, std::chrono::milliseconds(100));
    }
    waiting.erase(mine);
    if (taken)
      ++m_reading[server];
    // The next in line may go too, where the server takes another
    const bool next{!waiting.empty() && m_reading[server] < atOnce};
    if (waiting.empty())
      m_waiting.erase(server);
    lock.unlock();
    if (next)
      m_freed.notify_all();
    return taken;
  }

  void Give(const std::string& server)
  {
    {
      std::unique_lock lock(m_lock);
      if (--m_reading[server] == 0)
        m_reading.erase(server);
    }
    m_freed.notify_all();
  }

  std::mutex m_lock;
  std::condition_variable m_freed;
  //! server -> the probes reading it
  std::map<std::string, size_t> m_reading;
  //! server -> the places of the probes waiting for it, 0 for those of the video being added
  std::map<std::string, std::multiset<size_t>> m_waiting;
};

CServerTurns serverTurns;
std::atomic<int> scansRunning{0};

/*!
 \brief The SMB server a probe of a file reads, as the SMB client pools its connections, where the
 file, or the first file of a stack read through libsmbclient, is read through libsmbclient
 */
std::string SmbServerOf(const std::string& path)
{
#if defined(TARGET_POSIX) && defined(HAS_FILESYSTEM_SMB)
  // A stack of files on a share has no protocol of its own: its files are what are read
  if (URIUtils::IsStack(path))
  {
    std::vector<std::string> files;
    if (!XFILE::CStackDirectory::GetPaths(path, files))
      return {};
    for (const std::string& file : files)
      if (std::string server{SmbServerOf(file)}; !server.empty())
        return server;
    return {};
  }
  // The path as the file is opened: substituted first, as a special:// path may be substituted to
  // a share, and only then translated
  const CURL opened{URIUtils::SubstitutePath(path)};
  if (opened.IsProtocol("special"))
    return SmbServerOf(CSpecialProtocol::TranslatePath(opened));
  // as a bluray:// playlist path, whose host is the disc's path
  if (opened.HasParentInHostname())
    return SmbServerOf(opened.GetHostName());
  // Its server as the SMB client keys its connections: by the address the server's name resolves to
  if (opened.IsProtocol("smb"))
    return CSMB::GetServerKey(CSMB::GetResolvedUrl(opened));
#endif
  return {};
}

//! The probes at once: enough to keep reading while a probe waits on its file, few enough that the
//! files open, and the buffers they are read into, stay few, and a small device's cores free
constexpr size_t PROBES_AT_ONCE{4};
//! The probes at once where the device has the cores and the memory for more, as a probe that
//! mostly waits on the network reads more files with more at once
constexpr size_t PROBES_AT_ONCE_WITH_ROOM{6};
//! What a device needs for PROBES_AT_ONCE_WITH_ROOM: 8 cores, and 8 GB, of which a little less is
//! reported
constexpr unsigned int CORES_FOR_MORE_PROBES{8};
constexpr uint64_t MEMORY_FOR_MORE_PROBES{7ULL * 1024 * 1024 * 1024};

/*!
 \brief The probes' turns, given in the scan's order as its scraper calls are: of those waiting, the
 probe of the video the scan needs soonest goes first
 */
class CProbeSlots
{
public:
  //! \brief A turn, held for as long as it lives, unless the thread's scan stopped while it waited
  class CSlot
  {
  public:
    CSlot(CProbeSlots& slots, size_t place) : m_slots(slots), m_taken(slots.Take(place)) {}
    ~CSlot()
    {
      if (m_taken)
        m_slots.Give();
    }
    CSlot(const CSlot&) = delete;
    CSlot& operator=(const CSlot&) = delete;

    bool Taken() const { return m_taken; }

  private:
    CProbeSlots& m_slots;
    const bool m_taken;
  };

  size_t Waiting()
  {
    std::unique_lock lock(m_lock);
    return m_waiting.size();
  }

private:
  bool Take(size_t place)
  {
    const size_t slots{CScanProbe::ProbesAtOnce()};
    std::unique_lock lock(m_lock);
    const auto waiting{m_waiting.insert(place)};
    // The stop flag is set without waking anyone, so it is looked at again now and then
    bool taken{true};
    while (m_taken >= slots || place > *m_waiting.begin())
    {
      // Only a look-up gives up, as the scan adds no video looked up once it stopped, where it
      // may add one whose file it probes itself
      if (lookUpStop && *lookUpStop)
      {
        taken = false;
        break;
      }
      m_freed.wait_for(lock, std::chrono::milliseconds(100));
    }
    m_waiting.erase(waiting);
    if (taken)
      ++m_taken;
    // The next in line may go too, where a slot is left
    const bool next{!m_waiting.empty() && m_taken < slots};
    lock.unlock();
    if (next)
      m_freed.notify_all();
    return taken;
  }

  void Give()
  {
    {
      std::unique_lock lock(m_lock);
      --m_taken;
    }
    // All, as only the probe next in line may go
    m_freed.notify_all();
  }

  std::mutex m_lock;
  std::condition_variable m_freed;
  //! The places of the probes waiting, 0 for those of the video being added
  std::multiset<size_t> m_waiting;
  size_t m_taken{0};
};

CProbeSlots probeSlots;
} // namespace

CScanProbe::CScanning::CScanning()
{
  ++scansRunning;
}

CScanProbe::CScanning::~CScanning()
{
  --scansRunning;
}

bool CScanProbe::Scanning()
{
  return scansRunning > 0;
}

bool CScanProbe::GetFileStreamDetails(CFileItem* item,
                                      int listingFlags /* = 0 */,
                                      CStreamDetails* probed /* = nullptr */,
                                      CFolderListings* listings /* = nullptr */)
{
  if (!item)
    return false;

  std::string path{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->m_strFileNameAndPath : ""};
  if (path.empty())
    path = item->GetDynPath();

  return Run(path,
             [&]
             {
               return CDVDFileInfo::GetFileStreamDetails(item, listingFlags, probed,
                                                         XFILE::READ_NO_CACHE, listings);
             });
}

bool CScanProbe::GetFileDuration(const std::string& path, int& duration)
{
  return Run(path,
             [&] { return CDVDFileInfo::GetFileDuration(path, duration, XFILE::READ_NO_CACHE); });
}

size_t CScanProbe::ProbesOfItsServerAtOnce(const std::string& path)
{
#if defined(TARGET_POSIX) && defined(HAS_FILESYSTEM_SMB)
  // libsmbclient makes the server's calls on its contexts for it, one call at a time on each
  if (!SmbServerOf(path).empty())
    return CSMB::MaxContextsPerServer();
#endif
  return 0;
}

bool CScanProbe::Run(const std::string& path, const std::function<bool()>& probe)
{
  const auto asked{CScanStats::Clock::now()};
  const size_t place{CVideoLookups::Place()};
  // Its server's turn first, so that the probes waiting for a busy server hold no slot that the
  // probe of another file could take meanwhile
  std::optional<CServerTurns::CTurn> turn;
  // But none where the server takes as many at once as there are slots, which hold its probes to
  // that: a probe holding a turn while it waits for a slot would keep the one the scan needs sooner
  // waiting for the turn
  if (const size_t atOnce{ProbesOfItsServerAtOnce(path)}; atOnce > 0 && atOnce < ProbesAtOnce())
  {
    turn.emplace(serverTurns, SmbServerOf(path), atOnce, place);
    if (!turn->Taken())
      return false;
  }

  const CProbeSlots::CSlot slot{probeSlots, place};
  // A look-up of a scan that has stopped gives up: taking a turn or a slot looks at the stop only
  // while it waits, not where one is free or is freed for it
  if (!slot.Taken() || (lookUpStop && *lookUpStop))
    return false;

  const auto started{CScanStats::Clock::now()};
  const bool probed{probe()};
  const auto took{CScanStats::Clock::now() - started};
  if (auto* stats{CScanStats::Current()})
    stats->AddProbe(took, started - asked);
  if (CScanStats::Slow(took))
    CLog::Log(LOGINFO, "VideoInfoScanner: Probing {} took {:.1f} s", CURL::GetRedacted(path),
              std::chrono::duration<double>(took).count());
  return probed;
}

size_t CScanProbe::ProbesAtOnce()
{
  const auto settings{CServiceBroker::GetSettingsComponent()};
  const auto advanced{settings ? settings->GetAdvancedSettings() : nullptr};
  if (advanced && advanced->m_videoScannerProbes > 0)
    return static_cast<size_t>(advanced->m_videoScannerProbes);

  static const size_t probes{[]
                             {
                               KODI::MEMORY::MemoryStatus memory{};
                               KODI::MEMORY::GetMemoryStatus(&memory);
                               return ProbesAtOnceFor(std::thread::hardware_concurrency(),
                                                      memory.totalPhys);
                             }()};
  return probes;
}

size_t CScanProbe::ProbesAtOnceFor(unsigned int cores, uint64_t memory)
{
  return cores >= CORES_FOR_MORE_PROBES && memory >= MEMORY_FOR_MORE_PROBES
             ? PROBES_AT_ONCE_WITH_ROOM
             : PROBES_AT_ONCE;
}

size_t CScanProbe::Waiting()
{
  return probeSlots.Waiting() + serverTurns.Waiting();
}

bool IsDiscByName(const std::string& path)
{
  return URIUtils::IsDiscImage(path) || URIUtils::IsBDFile(path);
}

CDiscReadAhead::CDiscReadAhead(size_t ahead, size_t readers) : m_ahead(ahead), m_readers(readers)
{
}

CDiscReadAhead::~CDiscReadAhead()
{
  Stop();
}

void CDiscReadAhead::Queue(const std::string& disc, std::function<void()> read, bool held)
{
  std::unique_lock lock(m_lock);
  if (m_stopping || std::ranges::find(m_discs, disc, &Disc::path) != m_discs.end())
    return;

  m_discs.push_back(
      {.path = disc, .read = std::move(read), .state = held ? State::HELD : State::QUEUED});
  if (m_threads.size() < m_readers)
    m_threads.push_back(std::make_unique<CScanThread>("VideoDiscReader", [this] { Work(); }));
  m_changed.notify_all();
}

void CDiscReadAhead::Allow(const std::string& disc)
{
  std::unique_lock lock(m_lock);
  if (const auto held{std::ranges::find(m_discs, disc, &Disc::path)};
      held != m_discs.end() && held->state == State::HELD)
  {
    held->state = State::QUEUED;
    m_changed.notify_all();
  }
}

void CDiscReadAhead::Drop(const std::string& disc)
{
  std::unique_lock lock(m_lock);
  std::erase_if(m_discs,
                [&disc](const Disc& queued) { return queued.path == disc && queued.Waiting(); });
}

bool CDiscReadAhead::Take(const std::string& disc)
{
  std::unique_lock lock(m_lock);
  const auto taken{std::ranges::find(m_discs, disc, &Disc::path)};
  if (taken == m_discs.end())
    return false;

  for (auto passed{m_discs.begin()}; passed != taken;)
  {
    if (passed->state == State::READING)
    {
      passed->passed = true;
      ++passed;
      continue;
    }
    if (passed->state == State::READ)
      --m_held;
    passed = m_discs.erase(passed);
  }

  if (taken->Waiting())
  {
    m_discs.erase(taken);
    m_changed.notify_all();
    return false;
  }
  // One passed by a disc taken before it, which the scan has come back to, is kept for it
  taken->passed = false;
  // Those let go of above leave room for another to be read meanwhile
  m_changed.notify_all();
  const auto waiting{CScanStats::Clock::now()};
  m_changed.wait(lock, [&taken] { return taken->state == State::READ; });
  if (auto* stats{CScanStats::Current()})
    stats->AddDiscWait(CScanStats::Clock::now() - waiting);
  return true;
}

void CDiscReadAhead::Release(const std::string& disc)
{
  std::unique_lock lock(m_lock);
  if (const auto taken{std::ranges::find(m_discs, disc, &Disc::path)};
      taken != m_discs.end() && taken->state == State::READ)
  {
    m_discs.erase(taken);
    --m_held;
    m_changed.notify_all();
  }
}

void CDiscReadAhead::Abandon()
{
  std::unique_lock lock(m_lock);
  m_stopping = true;
  std::erase_if(m_discs, [](const Disc& queued) { return queued.Waiting(); });
  m_changed.notify_all();
}

void CDiscReadAhead::Stop()
{
  Abandon();
  m_threads.clear();

  std::unique_lock lock(m_lock);
  m_discs.clear();
  m_held = 0;
  m_stopping = false;
}

void CDiscReadAhead::Work()
{
  // A disc of episodes it reads is listed, which looks the library up \sa CVideoInfoScanner::Process
  const LIBRARY::CThreadConnection lookups;
  std::unique_lock lock(m_lock);
  while (true)
  {
    auto next{m_discs.end()};
    m_changed.wait(lock,
                   [this, &next]
                   {
                     if (m_stopping)
                       return true;
                     next = std::ranges::find_if(m_discs, [](const Disc& queued)
                                                 { return queued.state == State::QUEUED; });
                     return next != m_discs.end() && m_held < m_ahead;
                   });
    if (m_stopping)
      return;

    // Being read, it stays in the list until read, so the iterator does too
    next->state = State::READING;
    ++m_held;
    const std::function<void()> read{std::move(next->read)};
    lock.unlock();
    std::shared_ptr<void> keep;
    try
    {
      keep = ReadKeepingWhatIsCached(read);
    }
    catch (...)
    {
      CLog::LogF(LOGERROR, "Reading disc {} ahead failed", CURL::GetRedacted(next->path));
    }
    lock.lock();

    next->state = State::READ;
    next->keep = std::move(keep);
    if (next->passed)
    {
      m_discs.erase(next);
      --m_held;
    }
    m_changed.notify_all();
  }
}

std::vector<std::string> EpisodeDiscs(const std::vector<const EPISODE*>& files)
{
  std::vector<std::string> discs;
  for (const EPISODE* file : files)
  {
    if (IsDiscByName(file->strPath) && std::ranges::find(discs, file->strPath) == discs.end())
      discs.push_back(file->strPath);
  }
  return discs;
}
} // namespace KODI::VIDEO
