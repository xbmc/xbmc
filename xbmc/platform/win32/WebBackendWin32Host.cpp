/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "WebBackendWin32.h"
#include "filesystem/SpecialProtocol.h"
#include "input/InputManager.h"
#include "input/keyboard/XBMC_keyboard.h"
#include "utils/log.h"
#include "windowing/XBMC_events.h"
#include "windowing/windows/WinSystemWin32.h"

#include "platform/win32/CharsetConverter.h"

using namespace KODI::WEB;

namespace
{
constexpr const char* USER_DATA_FOLDER = "special://profile/webview2/";

class CWebBackendWin32KodiHost : public IWebBackendWin32Host
{
public:
  HWND GetWindow() const override
  {
    const auto* winSystem = dynamic_cast<CWinSystemWin32*>(CServiceBroker::GetWinSystem());
    return winSystem ? winSystem->GetHwnd() : nullptr;
  }

  CSize GetWindowSize() const override
  {
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    if (!winSystem)
      return {};
    return CSize(static_cast<float>(winSystem->GetWidth()),
                 static_cast<float>(winSystem->GetHeight()));
  }

  std::wstring GetUserDataFolder() const override
  {
    return KODI::PLATFORM::WINDOWS::ToW(CSpecialProtocol::TranslatePath(USER_DATA_FOLDER));
  }

  void AttachInput(KODI::KEYBOARD::IKeyboardEventHandler& keyboard) override
  {
    CServiceBroker::GetInputManager().RegisterKeyboardEventHandler(&keyboard);
  }

  void DetachInput(KODI::KEYBOARD::IKeyboardEventHandler& keyboard) override
  {
    CServiceBroker::GetInputManager().UnregisterKeyboardEventHandler(&keyboard);
  }

  void PassKeyToKodi(const XBMC_keysym& keysym) override
  {
    XBMC_Event event{};
    event.type = XBMC_KEYDOWN;
    event.key.keysym = keysym;
    CServiceBroker::GetInputManager().OnEvent(event);
  }
};
} // namespace

std::unique_ptr<IWebBackend> KODI::WEB::CreatePlatformWebBackend()
{
  if (!CWebBackendWin32::IsRuntimeInstalled())
  {
    CLog::Log(LOGINFO, "CWebBackendWin32: no WebView2 runtime installed, no web views");
    return nullptr;
  }
  return std::make_unique<CWebBackendWin32>(std::make_unique<CWebBackendWin32KodiHost>());
}
