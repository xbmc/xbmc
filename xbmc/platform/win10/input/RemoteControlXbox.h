/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <string>

#include <winrt/Windows.Media.h>

class CRemoteControlXbox
{
public:
  CRemoteControlXbox();
  virtual ~CRemoteControlXbox();
  void Initialize();
  void Disconnect();
  //! Read the setting for the key handler on the view's thread, which must not read it while
  //! Kodi's thread may be reloading it
  void UpdateRemoteDelay();
  bool IsRemoteDevice(const std::wstring &deviceId) const;
  void HandleAcceleratorKey(const winrt::Windows::UI::Core::CoreDispatcher&,
                            const winrt::Windows::UI::Core::AcceleratorKeyEventArgs&);
  static bool IsMappedGamepadVirtualKey(winrt::Windows::System::VirtualKey vk);

private:
  void HandleMediaButton(const winrt::Windows::Media::SystemMediaTransportControlsButtonPressedEventArgs&);
  int32_t TranslateVirtualKey(winrt::Windows::System::VirtualKey vk);
  int32_t TranslateMediaKey(winrt::Windows::Media::SystemMediaTransportControlsButton mk);

  bool m_bInitialized;
  std::chrono::time_point<std::chrono::steady_clock> m_firstClickTime;
  uint32_t m_repeatCount;
  std::atomic<int> m_remoteDelay{0};
  winrt::event_token m_token;
  winrt::event_token m_mediatoken;
};
