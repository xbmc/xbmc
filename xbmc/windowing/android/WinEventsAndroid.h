/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "windowing/WinEvents.h"

#include <list>

class CWinEventsAndroid : public IWinEvents
{
public:
  void            MessagePush(XBMC_Event *newEvent);
  bool MessagePump() override;

private:
  size_t          GetQueueSize();

  CCriticalSection             m_eventsCond;
  std::list<XBMC_Event>        m_events;
};

