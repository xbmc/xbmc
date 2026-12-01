/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/generic/ScriptInvocationManager.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <set>

namespace ADDON
{
/*!
 \brief A gate for a scan's calls to its scrapers. The scan puts it on each of its threads with a
 CScope, and a scraper's call made on one of them takes its turn at the gate (see CScraper): the
 calls are made one at a time, as a scraper's provider expects, the one for the item the scan needs
 soonest first, and on one interpreter, where what a scraper fetched for one item is kept for the
 next. A call made on a thread with no gate goes ahead as it is. CancelAll() lets those waiting
 through.
 */
class CScraperCalls
{
public:
  using Clock = std::chrono::steady_clock;
  //! \brief The place in line of the calls made on the calling thread; the lowest goes first
  using PlaceOf = std::function<size_t()>;
  //! \brief Told, on the calling thread, of a call made at the gate: how long it took, and how
  //! long it waited for its turn
  using Observer = std::function<void(Clock::duration call, Clock::duration waited)>;

  //! \brief Calls one at a time, in no set order, as they all have the same place, told to no one
  CScraperCalls() = default;
  CScraperCalls(PlaceOf placeOf, Observer observer);
  CScraperCalls(const CScraperCalls&) = delete;
  CScraperCalls& operator=(const CScraperCalls&) = delete;

  //! \brief Lets the calls waiting go ahead, to be given up at once, and those to come
  void CancelAll();
  //! \brief The calls waiting for their turn
  size_t Waiting();

  //! \brief While one lives on a thread, the scraper calls made on it go through the gate: those
  //! that wait for their turn, and, on the gate's interpreter, those that don't, such as asking a
  //! scraper for the url an nfo holds
  class CScope
  {
  public:
    explicit CScope(CScraperCalls& calls);
    ~CScope();
    CScope(const CScope&) = delete;
    CScope& operator=(const CScope&) = delete;

  private:
    CScraperCalls* const m_previous;
    const CScriptInvocationManager::CAffinity::CScope m_interpreter;
  };

  //! \brief A call to a scraper, for as long as the turn lives, which waits for its turn at the
  //! gate of the calling thread, if it has one
  class CTurn
  {
  public:
    CTurn();
    ~CTurn();
    CTurn(const CTurn&) = delete;
    CTurn& operator=(const CTurn&) = delete;

  private:
    CScraperCalls* const m_calls;
    //! Whether it took its turn, which one a stop let through doesn't
    bool m_placed{false};
    //! When it asked for its turn, and when it took it
    const Clock::time_point m_asked{Clock::now()};
    Clock::time_point m_placedAt;
  };

private:
  const PlaceOf m_placeOf;
  const Observer m_observer;
  std::mutex m_lock;
  std::condition_variable m_freed;
  //! The places of the calls waiting
  std::multiset<size_t> m_waiting;
  bool m_calling{false};
  bool m_cancelled{false};
  CScriptInvocationManager::CAffinity m_affinity;
};

/*!
 \brief The order in which a scan reads the details of a source's shows from their scraper. A scraper
 may keep the episodes it fetched with a show's guide only until it is asked for the details of another
 show, as the TMDb TV scraper does, and would then fetch each again. So a show looked up ahead is
 searched for, but its details are read only once the scraper has been asked for the last episode of
 the shows before it.
 */
class CShowOrder
{
public:
  /*!
   \brief Wait until the scraper is done with the shows before one
   \param show the show's place among those looked up
   \param stop whether to wait no more, as the scan has stopped, which is looked at now and then
   \return false where it stopped, or ended, first
   */
  bool WaitFor(size_t show, const std::atomic<bool>& stop);
  //! \brief The scraper is done with a show, as it is with those before it
  void Done(size_t show);
  //! \brief None is waited for any more, as no more shows are added, or each is looked up in its turn
  void End();
  bool HasEnded();

  /*!
   \brief A show being added, for as long as it lives. The scraper is then done with it. Where no show is
   added after it, as Added() wasn't told otherwise, which it isn't where an exception ends it, those
   waiting are let go.
   */
  class CAdding
  {
  public:
    CAdding(CShowOrder& order, size_t show) : m_order(order), m_show(show) {}
    ~CAdding()
    {
      if (m_next)
        Done();
      else
        m_order.End();
    }
    CAdding(const CAdding&) = delete;
    CAdding& operator=(const CAdding&) = delete;

    //! \brief The scraper has been asked for all of it, though not all is added
    void Done() { m_order.Done(m_show); }
    //! \param next whether the next show is added \return the same
    bool Added(bool next)
    {
      m_next = next;
      return next;
    }

  private:
    CShowOrder& m_order;
    const size_t m_show;
    bool m_next{false};
  };

private:
  std::mutex m_lock;
  std::condition_variable m_changed;
  //! How many of the shows, from the first, the scraper is done with
  size_t m_done{0};
  bool m_ended{false};
};
} // namespace ADDON
