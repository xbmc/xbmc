/*
 *  Copyright (C) 2019 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/Platform.h"

#include <atomic>

class CPlatformPosix : public CPlatform
{
public:
  bool InitStageOne() override;

  static bool TestQuitFlag();
  static bool IsQuitRequested(); ///< as TestQuitFlag(), but keeps the request
  static void RequestQuit();

private:
  static std::atomic_flag ms_signalFlag;
};
