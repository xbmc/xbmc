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

using namespace PVR;
using namespace KODI::WEB;

namespace
{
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

int CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCKey key)
{
  if (key >= XBMCK_0 && key <= XBMCK_9)
    return '0' + (key - XBMCK_0);

  switch (key)
  {
    case XBMCK_LEFT:
      return HBBTV::KEYCODE_LEFT;
    case XBMCK_UP:
      return HBBTV::KEYCODE_UP;
    case XBMCK_RIGHT:
      return HBBTV::KEYCODE_RIGHT;
    case XBMCK_DOWN:
      return HBBTV::KEYCODE_DOWN;
    case XBMCK_RETURN:
    case XBMCK_KP_ENTER:
    case XBMCK_OK:
      return HBBTV::KEYCODE_ENTER;
    case XBMCK_BACKSPACE:
    case XBMCK_BROWSER_BACK:
      return HBBTV::KEYCODE_BACK;
    // The letters stand in for the colour keys on a keyboard.
    case XBMCK_RED:
    case XBMCK_r:
      return HBBTV::KEYCODE_RED;
    case XBMCK_GREEN:
    case XBMCK_g:
      return HBBTV::KEYCODE_GREEN;
    case XBMCK_YELLOW:
    case XBMCK_y:
      return HBBTV::KEYCODE_YELLOW;
    case XBMCK_BLUE:
    case XBMCK_b:
      return HBBTV::KEYCODE_BLUE;
    case XBMCK_PLAY:
      return HBBTV::KEYCODE_PLAY;
    case XBMCK_PAUSE:
      return HBBTV::KEYCODE_PAUSE;
    case XBMCK_MEDIA_PLAY_PAUSE:
      return HBBTV::KEYCODE_PLAY_PAUSE;
    case XBMCK_MEDIA_STOP:
      return HBBTV::KEYCODE_STOP;
    case XBMCK_MEDIA_REWIND:
      return HBBTV::KEYCODE_REWIND;
    case XBMCK_MEDIA_FASTFORWARD:
      return HBBTV::KEYCODE_FAST_FWD;
    default:
      return 0;
  }
}
