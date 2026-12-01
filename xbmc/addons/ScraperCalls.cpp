/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScraperCalls.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace ADDON
{
namespace
{
//! The gate of the calling thread's scan, if it is a scan's
thread_local CScraperCalls* t_gate{nullptr};
} // unnamed namespace

CScraperCalls::CScraperCalls(PlaceOf placeOf, Observer observer)
  : m_placeOf(std::move(placeOf)),
    m_observer(std::move(observer))
{
}

void CScraperCalls::CancelAll()
{
  {
    std::unique_lock lock(m_lock);
    m_cancelled = true;
  }
  m_freed.notify_all();
}

size_t CScraperCalls::Waiting()
{
  std::unique_lock lock(m_lock);
  return m_waiting.size();
}

CScraperCalls::CScope::CScope(CScraperCalls& calls)
  : m_previous(std::exchange(t_gate, &calls)),
    m_interpreter(calls.m_affinity)
{
}

CScraperCalls::CScope::~CScope()
{
  t_gate = m_previous;
}

CScraperCalls::CTurn::CTurn() : m_calls(t_gate)
{
  if (!m_calls)
    return;

  std::unique_lock lock(m_calls->m_lock);
  const size_t place{m_calls->m_placeOf ? m_calls->m_placeOf() : 0};
  const auto waiting{m_calls->m_waiting.insert(place)};
  m_calls->m_freed.wait(lock,
                        [this, place]
                        {
                          return (!m_calls->m_calling && place <= *m_calls->m_waiting.begin()) ||
                                 m_calls->m_cancelled;
                        });
  m_calls->m_waiting.erase(waiting);
  if (!m_calls->m_cancelled)
  {
    m_calls->m_calling = true;
    m_placed = true;
    m_placedAt = Clock::now();
  }
}

CScraperCalls::CTurn::~CTurn()
{
  if (!m_calls)
    return;

  // Before the turn is handed on, so that the times of calls made in turn don't overlap
  const Clock::time_point ended{Clock::now()};
  {
    std::unique_lock lock(m_calls->m_lock);
    if (m_placed)
      m_calls->m_calling = false;
  }
  // All, as only the call next in line may go
  m_calls->m_freed.notify_all();

  if (m_placed && m_calls->m_observer)
    m_calls->m_observer(ended - m_placedAt, m_placedAt - m_asked);
}

bool CShowOrder::WaitFor(size_t show, const std::atomic<bool>& stop)
{
  std::unique_lock lock(m_lock);
  while (m_done < show)
  {
    // The stop flag is set without waking anyone
    if (stop || m_ended)
      return false;
    m_changed.wait_for(lock, std::chrono::milliseconds(100));
  }
  return !stop && !m_ended;
}

void CShowOrder::Done(size_t show)
{
  {
    std::unique_lock lock(m_lock);
    m_done = std::max(m_done, show + 1);
  }
  m_changed.notify_all();
}

void CShowOrder::End()
{
  {
    std::unique_lock lock(m_lock);
    m_ended = true;
  }
  m_changed.notify_all();
}

bool CShowOrder::HasEnded()
{
  std::unique_lock lock(m_lock);
  return m_ended;
}
} // namespace ADDON
