/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <functional>

namespace KODI::WEB
{

//! Whether the page of the web player's view is shown during the play.
class CWebPlayerVisibility
{
public:
  //! \param show shows or hides the page, called on the thread of the call that decides it
  explicit CWebPlayerVisibility(std::function<void(bool shown)> show);

  //! A new play, not started, its page not shown.
  void Reset();

  //! The view of the play was created; its page is shown.
  void ViewCreated();

  //! The play starts; false if it started already.
  bool Start(bool behindWindows, bool awaitWindow);

  //! The play or its view ended.
  void End();

  //! For every frame Kodi renders, whether the fullscreen web window is active.
  void Update(bool webWindowActive);

private:
  const std::function<void(bool shown)> m_show;
  CCriticalSection m_section;
  bool m_started{false};
  bool m_behindWindows{false};
  bool m_awaitingWindow{false};
  bool m_shown{false};
};

} // namespace KODI::WEB
