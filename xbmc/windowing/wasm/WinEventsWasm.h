/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "input/touch/ITouchInputHandler.h"
#include "windowing/WinEvents.h"
#include "windowing/XBMC_events.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <vector>

class CWinEventsWasm : public IWinEvents
{
public:
  CWinEventsWasm();
  ~CWinEventsWasm() override;

  bool MessagePump() override;

  void MessagePush(const XBMC_Event& newEvent);

  struct Touch
  {
    TouchInput event;
    int id; //!< the browser's identifier for the touch
    float x;
    float y;
    int64_t time; //!< nanoseconds
    bool lastOfEvent; //!< the last touch the browser reported in its event
  };
  //! \brief Queues the touches of one browser event together.
  void TouchPush(const std::vector<Touch>& touches);

  //! \brief Remembers a key whose press was not passed to Kodi.
  void AddSwallowedKey(unsigned long keyCode);
  //! \return whether the key's press was swallowed
  bool RemoveSwallowedKey(unsigned long keyCode);

  //! \return the browser's device pixels per CSS pixel
  static double DevicePixelRatio();

  //! \brief Scales pointer positions, which arrive in CSS pixels, by scale from now on, to
  //! match the render resolution.
  void SetPointerScale(double scale);
  double GetPointerScale() const { return m_pointerScale; }

private:
  void ProcessProxyCallbacks();
  void DispatchQueuedTouches();
  bool DispatchQueuedEvents();
  bool RepeatHeldOk();

  std::mutex m_mutex;
  std::deque<XBMC_Event> m_events;
  std::deque<Touch> m_touches;

  //! Kodi's pointer number for each touch the browser reported down. Like
  //! Android's pointer indices, which CGenericTouchInputHandler expects, the
  //! numbers stay packed from 0.
  std::map<int, int32_t> m_touchPointers;

  // The last press of OK while it is held. RepeatHeldOk() repeats it.
  std::optional<XBMC_Event> m_heldOk;
  std::chrono::steady_clock::time_point m_heldOkTime;

  std::atomic<double> m_pointerScale{1.0};

  // Keys whose press was not passed to Kodi. Their release must be dropped too,
  // or Kodi's long-press handling acts on a release it never saw the press for.
  // Only used on the browser thread.
  std::unordered_set<unsigned long> m_swallowedKeys;
};
