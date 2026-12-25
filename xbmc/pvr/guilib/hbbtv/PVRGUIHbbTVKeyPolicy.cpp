/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRGUIHbbTVKeyPolicy.h"

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/InputManager.h"
#include "messaging/ApplicationMessenger.h"
#include "pvr/PVRChannelNumberInputHandler.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/PVRGUIActionsChannels.h"
#include "pvr/guilib/PVRGUIChannelNavigator.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/hbbtv/PVRHbbTVKeys.h"
#include "web/WebRemoteKeys.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>

using namespace PVR;
using namespace KODI::WEB;

namespace
{
constexpr std::pair<WebRemoteKey, int> VIRTUAL_KEYS[] = {
    {WebRemoteKey::LEFT, HBBTV::KEYCODE_LEFT},
    {WebRemoteKey::RIGHT, HBBTV::KEYCODE_RIGHT},
    {WebRemoteKey::UP, HBBTV::KEYCODE_UP},
    {WebRemoteKey::DOWN, HBBTV::KEYCODE_DOWN},
    {WebRemoteKey::ENTER, HBBTV::KEYCODE_ENTER},
    {WebRemoteKey::BACK, HBBTV::KEYCODE_BACK},
    {WebRemoteKey::RED, HBBTV::KEYCODE_RED},
    {WebRemoteKey::GREEN, HBBTV::KEYCODE_GREEN},
    {WebRemoteKey::YELLOW, HBBTV::KEYCODE_YELLOW},
    {WebRemoteKey::BLUE, HBBTV::KEYCODE_BLUE},
    {WebRemoteKey::PLAY, HBBTV::KEYCODE_PLAY},
    {WebRemoteKey::PAUSE, HBBTV::KEYCODE_PAUSE},
    {WebRemoteKey::PLAY_PAUSE, HBBTV::KEYCODE_PLAY_PAUSE},
    {WebRemoteKey::STOP, HBBTV::KEYCODE_STOP},
    {WebRemoteKey::REWIND, HBBTV::KEYCODE_REWIND},
    {WebRemoteKey::FAST_FORWARD, HBBTV::KEYCODE_FAST_FWD},
};

// The letters stand in for the colour keys on a keyboard.
constexpr std::pair<XBMCKey, int> COLOUR_LETTERS[] = {
    {XBMCK_r, HBBTV::KEYCODE_RED},
    {XBMCK_g, HBBTV::KEYCODE_GREEN},
    {XBMCK_y, HBBTV::KEYCODE_YELLOW},
    {XBMCK_b, HBBTV::KEYCODE_BLUE},
};

// Skins that do not know the remote keys dialog keep Kodi's handling of select.
bool HasRemoteKeysDialog()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  const auto skin = gui ? gui->GetSkinInfo() : nullptr;
  return skin && skin->HasSkinFile("DialogPVRRemoteKeys.xml");
}

bool IsSelect(const WebKey& key)
{
  return CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(key.keysym.sym) == HBBTV::KEYCODE_ENTER;
}
} // unnamed namespace

int CPVRGUIHbbTVKeyPolicy::MediaWindowWithInput()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  const int window = gui ? gui->GetWindowManager().GetMediaWindowWithInput() : WINDOW_INVALID;
  if (window == WINDOW_INVALID)
    return WINDOW_INVALID;

  auto& channels = CServiceBroker::GetPVRManager().Get<PVR::GUI::Channels>();
  if (channels.GetChannelNavigator().IsPreview() ||
      channels.GetChannelSwitchingInputHandler().HasChannelNumber())
    return WINDOW_INVALID;

  return window;
}

bool CPVRGUIHbbTVKeyPolicy::KodiTakesKeys() const
{
  return MediaWindowWithInput() == WINDOW_INVALID || m_application.IsTextInputActive();
}

bool CPVRGUIHbbTVKeyPolicy::PageWantsKey(const WebKey& key) const
{
  const int virtualKey = VirtualKeyFor(key.keysym.sym);
  return virtualKey != 0 && m_application.AcceptsKey(virtualKey);
}

bool CPVRGUIHbbTVKeyPolicy::PageHasTextFocus() const
{
  return m_application.HasTextFocus();
}

bool CPVRGUIHbbTVKeyPolicy::KeepsPress(const WebKey& key, bool pageWantsKey) const
{
  // Select and the keys Kodi maps a long press of: a short press is delivered on release.
  // Holding select shows the remote keys, holding another key runs Kodi's long press action.
  // The remote's OK the application did not ask for stays Kodi's key, its long press included.
  const bool select = IsSelect(key) && (pageWantsKey || key.keysym.sym != XBMCK_OK);
  return (select && HasRemoteKeysDialog()) ||
         (pageWantsKey && CServiceBroker::GetInputManager().HasLongpressMapping(
                              MediaWindowWithInput(), key.keysym));
}

void CPVRGUIHbbTVKeyPolicy::OnKeyHeld(const WebKey& key)
{
  if (IsSelect(key) && HasRemoteKeysDialog())
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTIVATE_WINDOW,
                                               WINDOW_DIALOG_PVR_REMOTE_KEYS, 0);
  else
    CServiceBroker::GetInputManager().QueueLongpress(MediaWindowWithInput(), key.keysym);
}

bool CPVRGUIHbbTVKeyPolicy::DeliverKey(const WebKey& key, bool down, bool keptPress)
{
  // Arrows, Enter and digits carry the same code in the browser and in HbbTV, so the real
  // event, Enter's for the remote's OK, can go through. The other keys only exist as HbbTV codes.
  const int virtualKey = VirtualKeyFor(key.keysym.sym);
  if (virtualKey == HBBTV::KEYCODE_ENTER ||
      (virtualKey >= HBBTV::KEYCODE_LEFT && virtualKey <= HBBTV::KEYCODE_DOWN) ||
      (virtualKey >= '0' && virtualKey <= '9'))
    return m_application.SendKeyInPlaceOf(key, down, keptPress);

  if (down || keptPress)
    m_application.SendKeyEvent(virtualKey, true);
  if (!down)
    m_application.SendKeyEvent(virtualKey, false);
  return true;
}

int CPVRGUIHbbTVKeyPolicy::VirtualKeyOf(WebRemoteKey key)
{
  if (key >= WebRemoteKey::DIGIT_0 && key <= WebRemoteKey::DIGIT_9)
    return '0' + static_cast<int>(key) - static_cast<int>(WebRemoteKey::DIGIT_0);
  const auto entry = std::ranges::find(VIRTUAL_KEYS, key, &std::pair<WebRemoteKey, int>::first);
  return entry != std::end(VIRTUAL_KEYS) ? entry->second : 0;
}

int CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCKey key)
{
  const auto letter = std::ranges::find(COLOUR_LETTERS, key, &std::pair<XBMCKey, int>::first);
  if (letter != std::end(COLOUR_LETTERS))
    return letter->second;
  const std::optional<WebRemoteKey> remoteKey = WebRemoteKeyFor(key);
  return remoteKey ? VirtualKeyOf(*remoteKey) : 0;
}

int CPVRGUIHbbTVKeyPolicy::VirtualKeyForAction(int actionId)
{
  const std::optional<WebRemoteKey> remoteKey = WebRemoteKeyOfActionId(actionId);
  return remoteKey ? VirtualKeyOf(*remoteKey) : 0;
}
