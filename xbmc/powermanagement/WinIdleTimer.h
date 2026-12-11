/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Stopwatch.h"

class CWinIdleTimer : public CStopWatch
{
public:
  void StartZero();

  // Keep the system and display awake while a video is playing. Power requests
  // are overridden by user-initiated sleep, unlike periodic
  // SetThreadExecutionState calls.
  static void SetKeepAwake(bool active);

  // Called after resume, when Windows has ended all power requests.
  static void ResetKeepAwake();
};

