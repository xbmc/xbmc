/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/generic/ScriptInvocationManager.h"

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
} // namespace ADDON
