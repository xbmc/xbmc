/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <memory>
#include <vector>

#include <libinput.h>
#include <libudev.h>

class CLibInputKeyboard;
class CLibInputPointer;
class CLibInputSettings;
class CLibInputTouch;

class CLibInputHandler : CThread
{
public:
  CLibInputHandler();
  ~CLibInputHandler() override;

  void Start();
  void Suspend();
  void Resume();

  bool SetKeymap(const std::string& layout);

private:
  void Process() override;
  void ProcessEvent(libinput_event *ev);
  void DeviceAdded(libinput_device *dev);
  void DeviceRemoved(libinput_device *dev);

  CCriticalSection m_libinputSection;
  udev *m_udev;
  libinput* m_li{nullptr};
  int m_liFd;

  std::unique_ptr<CLibInputKeyboard> m_keyboard;
  std::unique_ptr<CLibInputPointer> m_pointer;
  std::unique_ptr<CLibInputSettings> m_settings;
  std::unique_ptr<CLibInputTouch> m_touch;
  std::vector<libinput_device*> m_devices;
};

