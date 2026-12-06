/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "scan/ScanStats.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

class CThread;

namespace KODI::SCAN
{
/*!
 \brief Looks a batch of items up on a few threads, and hands each back to the calling thread in
 the order it was given, as soon as it and those before it have been looked up.

 A look-up neither writes to the database nor shows a dialog: the calling thread writes the items
 as they are handed back.
 */
class CScanLookups
{
public:
  /*!
   \param workers the number of threads to look them up on; with one, each item is looked up and
   handed back before the next is looked up
   \param lookUp looks item i up, on any thread
   \param handBack takes item i once it and those before it have been looked up, on the calling
   thread, and returns false to look up no more
   \param stop whether to look up no more, as the scan is cancelled. A look-up waiting for an
   add-on's script, such as a python scraper's call, stops waiting once it is set.
   \param window the most items looked up and not yet handed back, the one being handed back
   among them; 0 for 8 a thread
   \param beforeWaiting called on the calling thread before it waits for the next item to be
   looked up (with one thread, before it looks the item up), or for the look-ups in flight as a
   refused item ends the run, and not while the next is ready; returns false to hand back no more
   */
  static void Run(size_t count,
                  size_t workers,
                  const std::function<void(size_t)>& lookUp,
                  const std::function<bool(size_t)>& handBack,
                  const std::atomic<bool>& stop,
                  size_t window = 0,
                  const std::function<bool()>& beforeWaiting = {});

  /*!
   \brief A run that items are added to while those added before are handed back, so that the
   next items are looked up while the last of those before them are. Its threads are made once,
   and the items are numbered on from one addition to the next. Run() is one addition, all handed
   back.
   */
  class CRun
  {
  public:
    //! \param workers, stop, window as Run()'s
    CRun(size_t workers, const std::atomic<bool>& stop, size_t window = 0);
    //! Looks up no more, and waits for the look-ups running
    ~CRun();
    CRun(const CRun&) = delete;
    CRun& operator=(const CRun&) = delete;

    /*!
     \brief Add items, to be looked up after those added before
     \param lookUp looks up item i of these, given its index in the run too, on any thread
     \return the index in the run of the first of them
     */
    size_t Add(size_t count, std::function<void(size_t, size_t)> lookUp);
    /*!
     \brief Hand the items of the run back in order, as Run() does, up to the one at \p end
     \param handBack as Run()'s, given the item's index in the run
     \param beforeWaiting as Run()'s
     \return false where the run ended first, as an item was refused, or not looked up as the scan
     stopped: it then looks up and hands back no more
     */
    bool HandBack(size_t end,
                  const std::function<bool(size_t)>& handBack,
                  const std::function<bool()>& beforeWaiting = {});

  private:
    void Work();
    void LookUp(size_t index);
    //! Looks up and hands back no more, once the look-ups running are done
    void End();

    struct Addition
    {
      size_t first;
      std::function<void(size_t, size_t)> lookUp;
    };

    const size_t m_workers;
    const std::atomic<bool>& m_stop;
    const size_t m_window;
    //! The statistics of the scan the run looks up for, which its threads count to
    CScanStats* const m_stats{CScanStats::Current()};
    std::mutex m_lock;
    std::condition_variable m_changed;
    //! In the order added, so by the index of their first items. A deque, so that a look-up
    //! running keeps its addition while another is added.
    std::deque<Addition> m_additions;
    //! Whether each item added has been looked up
    std::vector<char> m_done;
    size_t m_next{0};
    size_t m_handedBack{0};
    bool m_ended{false};
    std::vector<std::unique_ptr<CThread>> m_threads;
  };

  /*!
   \brief The item looked up on a thread, for as long as one lives there: the scraper's calls and
   the probes made for it wait for those of the item being added and of the items before it
   */
  class CPlace
  {
  public:
    //! \param place the item's index in its run
    explicit CPlace(size_t place);
    ~CPlace();
    CPlace(const CPlace&) = delete;
    CPlace& operator=(const CPlace&) = delete;

  private:
    const size_t m_previous;
  };
  //! \brief The place in its run, from 1, of the item the calling thread looks up, or 0 for the
  //! item being added
  static size_t Place();
};

/*!
 \brief The probes a scan makes of an item's file. A probe reads the start of a file, and its index
 where that is elsewhere, so it opens the file without the file cache, whose thread would read on
 ahead of that into buffers of its own for as long as the file is open.

 No more than ProbesAtOnce() run at once, as each holds a file open and reads it into buffers of its
 own, the probe of the item the scan needs soonest first. Where the file's client makes a server's
 calls on a few connections, a call at a time on each, no more of the server's probes run at once
 than it has connections.
 */
class CScanProbes
{
public:
  /*!
   \brief How many of the scan's probes may read the server of a file, or of the first file of a
   stack read through libsmbclient, at once: as many as the SMB client gives the server contexts,
   which take one call at a time each
   \return the probes, or 0 where the file's client sets no such limit
   */
  static size_t ProbesOfItsServerAtOnce(const std::string& path);

  /*!
   \brief Runs a probe of the file at path once it has its turn, among no more of the scan's probes
   of the file's server than ProbesOfItsServerAtOnce()
   \return what the probe returns, or false, without probing, where it waited for its turn in a
   look-up of a scan that stopped meanwhile, whose item the scan won't add
   */
  static bool Run(const std::string& path, const std::function<bool()>& probe);

  /*!
   \brief How many probes run at once: <videoscanner><probes> in advancedsettings.xml, else the
   device's default (ProbesAtOnceFor())
   */
  static size_t ProbesAtOnce();
  /*!
   \brief The probes at once by default on a device with the logical cores and the physical memory
   (bytes) given: 6 with 8 cores and 8 GB, else 4
   */
  static size_t ProbesAtOnceFor(unsigned int cores, uint64_t memory);
  //! \brief The probes waiting for their turn
  static size_t Waiting();

  //! \brief A scan running, for as long as it lives
  class CScanning
  {
  public:
    CScanning();
    ~CScanning();
    CScanning(const CScanning&) = delete;
    CScanning& operator=(const CScanning&) = delete;
  };
  static bool Scanning();
};

/*!
 \brief Reads items ahead of a scan, on threads of its own, so that the scan finds what it reads of
 an item in the cache rather than waiting on it.
 */
class CScanReadAhead
{
public:
  /*!
   \param ahead how many items at most are read, or being read, and not yet released
   \param readers how many are read at once
   \param readerScope called on each reader thread as it starts, and what it returns lives as long
   as the thread does, for what a read needs of the thread, such as a library connection
   */
  CScanReadAhead(size_t ahead,
                 size_t readers,
                 std::function<std::shared_ptr<void>()> readerScope = {});
  ~CScanReadAhead();
  CScanReadAhead(const CScanReadAhead&) = delete;
  CScanReadAhead& operator=(const CScanReadAhead&) = delete;

  /*!
   \brief Read an item as \p read does, unless it is queued already
   \param held whether it waits to be read until Allow() or Drop() says whether the scan needs it
   */
  void Queue(const std::string& item, std::function<void()> read, bool held = false);
  //! \brief Read an item held until the scan was known to need it
  void Allow(const std::string& item);
  //! \brief Read no item the scan turns out not to need, unless it is being read already
  void Drop(const std::string& item);
  /*!
   \brief Take an item, as the scan comes to it. One being read is waited for, and one not yet read
   is left to the scan. Those queued before it are let go of, as the scan has passed them.
   \return whether the item was read ahead, to be released once the scan is done with it
   */
  bool Take(const std::string& item);
  //! \brief The scan is done with an item it took, which may leave the cache
  void Release(const std::string& item);
  //! \brief Read no more, without waiting for the item being read
  void Abandon();
  //! \brief Read no more, and wait for the item being read
  void Stop();

  //! \brief An item taken for as long as it lives
  class CTaken
  {
  public:
    CTaken(CScanReadAhead& reads, std::string item)
      : m_reads(reads),
        m_item(std::move(item)),
        m_taken(m_reads.Take(m_item))
    {
    }
    ~CTaken()
    {
      if (m_taken)
        m_reads.Release(m_item);
    }
    CTaken(const CTaken&) = delete;
    CTaken& operator=(const CTaken&) = delete;

  private:
    CScanReadAhead& m_reads;
    std::string m_item;
    bool m_taken;
  };

private:
  void Work();

  enum class State
  {
    HELD,
    QUEUED,
    READING,
    READ,
  };
  struct Item
  {
    std::string path;
    std::function<void()> read;
    State state{State::QUEUED};
    //! Passed by the scan while being read, so let go of once read
    bool passed{false};
    //! Keeps what reading the item cached until the scan lets go of it, as the cache would
    //! otherwise drop the items read longest ago first, the next the scan comes to
    std::shared_ptr<void> keep{};

    bool Waiting() const { return state == State::HELD || state == State::QUEUED; }
  };

  const size_t m_ahead;
  const size_t m_readers;
  const std::function<std::shared_ptr<void>()> m_readerScope;
  std::mutex m_lock;
  std::condition_variable m_changed;
  //! In the order queued, until taken and released or let go of
  std::list<Item> m_items;
  //! The items being read or read, and not yet let go of
  size_t m_held{0};
  bool m_stopping{false};
  std::vector<std::unique_ptr<CThread>> m_threads;
};
} // namespace KODI::SCAN
