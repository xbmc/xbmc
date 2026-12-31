/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Stopwatch.h"

/*!
 * \brief Stopwatch that also resets the OS system idle timer when restarted
 *        (Win32 only).
 */
class CWinIdleTimer : public CStopWatch
{
public:
  void StartZero();
};

/*!
 * \brief Stopwatch that also resets the OS display idle timer when restarted,
 *        unless Kodi is minimized, hidden or has turned the display off.
 *
 * On Win32, while Kodi is minimized or hidden, a running external player still
 * resets both the display and system idle timers, and other unpaused playback
 * only the system one.
 */
class CWinDisplayIdleTimer : public CStopWatch
{
public:
  void StartZero();
};
