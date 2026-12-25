/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebRemoteKeys.h"

#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/XBMC_vkeys.h"
#include "input/keymaps/keyboard/KeyIDs.h"
#include "input/keymaps/remote/IRRemoteIDs.h"

#include <algorithm>
#include <iterator>
#include <utility>

#if defined(TARGET_LINUX)
#include <linux/input-event-codes.h>
#endif

using namespace KODI::WEB;

namespace
{
constexpr std::pair<int, WebRemoteKey> ACTION_KEYS[] = {
    {ACTION_MOVE_LEFT, WebRemoteKey::LEFT},
    {ACTION_MOVE_RIGHT, WebRemoteKey::RIGHT},
    {ACTION_MOVE_UP, WebRemoteKey::UP},
    {ACTION_MOVE_DOWN, WebRemoteKey::DOWN},
    {ACTION_SELECT_ITEM, WebRemoteKey::ENTER},
    {ACTION_ENTER, WebRemoteKey::ENTER},
    {ACTION_NAV_BACK, WebRemoteKey::BACK},
    {ACTION_PAGE_UP, WebRemoteKey::PAGE_UP},
    {ACTION_PAGE_DOWN, WebRemoteKey::PAGE_DOWN},
    {ACTION_TELETEXT_RED, WebRemoteKey::RED},
    {ACTION_TELETEXT_GREEN, WebRemoteKey::GREEN},
    {ACTION_TELETEXT_YELLOW, WebRemoteKey::YELLOW},
    {ACTION_TELETEXT_BLUE, WebRemoteKey::BLUE},
    {ACTION_PLAYER_PLAY, WebRemoteKey::PLAY},
    {ACTION_PAUSE, WebRemoteKey::PAUSE},
    {ACTION_PLAYER_PLAYPAUSE, WebRemoteKey::PLAY_PAUSE},
    {ACTION_STOP, WebRemoteKey::STOP},
    {ACTION_PLAYER_FORWARD, WebRemoteKey::FAST_FORWARD},
    {ACTION_PLAYER_REWIND, WebRemoteKey::REWIND},
    {ACTION_NEXT_ITEM, WebRemoteKey::NEXT},
    {ACTION_PREV_ITEM, WebRemoteKey::PREVIOUS},
    {ACTION_CHANNEL_UP, WebRemoteKey::CHANNEL_UP},
    {ACTION_CHANNEL_DOWN, WebRemoteKey::CHANNEL_DOWN},
    {ACTION_SHOW_INFO, WebRemoteKey::INFO},
};

constexpr std::pair<unsigned int, WebRemoteKey> REMOTE_BUTTON_KEYS[] = {
    {XINPUT_IR_REMOTE_LEFT, WebRemoteKey::LEFT},
    {XINPUT_IR_REMOTE_RIGHT, WebRemoteKey::RIGHT},
    {XINPUT_IR_REMOTE_UP, WebRemoteKey::UP},
    {XINPUT_IR_REMOTE_DOWN, WebRemoteKey::DOWN},
    {XINPUT_IR_REMOTE_SELECT, WebRemoteKey::ENTER},
    {XINPUT_IR_REMOTE_BACK, WebRemoteKey::BACK},
    {XINPUT_IR_REMOTE_CHANNEL_PLUS, WebRemoteKey::CHANNEL_UP},
    {XINPUT_IR_REMOTE_CHANNEL_MINUS, WebRemoteKey::CHANNEL_DOWN},
    {XINPUT_IR_REMOTE_0, WebRemoteKey::DIGIT_0},
    {XINPUT_IR_REMOTE_1, WebRemoteKey::DIGIT_1},
    {XINPUT_IR_REMOTE_2, WebRemoteKey::DIGIT_2},
    {XINPUT_IR_REMOTE_3, WebRemoteKey::DIGIT_3},
    {XINPUT_IR_REMOTE_4, WebRemoteKey::DIGIT_4},
    {XINPUT_IR_REMOTE_5, WebRemoteKey::DIGIT_5},
    {XINPUT_IR_REMOTE_6, WebRemoteKey::DIGIT_6},
    {XINPUT_IR_REMOTE_7, WebRemoteKey::DIGIT_7},
    {XINPUT_IR_REMOTE_8, WebRemoteKey::DIGIT_8},
    {XINPUT_IR_REMOTE_9, WebRemoteKey::DIGIT_9},
    {XINPUT_IR_REMOTE_RED, WebRemoteKey::RED},
    {XINPUT_IR_REMOTE_GREEN, WebRemoteKey::GREEN},
    {XINPUT_IR_REMOTE_YELLOW, WebRemoteKey::YELLOW},
    {XINPUT_IR_REMOTE_BLUE, WebRemoteKey::BLUE},
    {XINPUT_IR_REMOTE_PLAY, WebRemoteKey::PLAY},
    {XINPUT_IR_REMOTE_PAUSE, WebRemoteKey::PAUSE},
    {XINPUT_IR_REMOTE_STOP, WebRemoteKey::STOP},
    {XINPUT_IR_REMOTE_FORWARD, WebRemoteKey::FAST_FORWARD},
    {XINPUT_IR_REMOTE_REVERSE, WebRemoteKey::REWIND},
    {XINPUT_IR_REMOTE_SKIP_PLUS, WebRemoteKey::NEXT},
    {XINPUT_IR_REMOTE_SKIP_MINUS, WebRemoteKey::PREVIOUS},
    {XINPUT_IR_REMOTE_INFO, WebRemoteKey::INFO},
};

constexpr std::pair<unsigned int, WebRemoteKey> KEYBOARD_VKEY_KEYS[] = {
    {XBMCVK_LEFT, WebRemoteKey::LEFT},
    {XBMCVK_RIGHT, WebRemoteKey::RIGHT},
    {XBMCVK_UP, WebRemoteKey::UP},
    {XBMCVK_DOWN, WebRemoteKey::DOWN},
    {XBMCVK_RETURN, WebRemoteKey::ENTER},
    {XBMCVK_NUMPADENTER, WebRemoteKey::ENTER},
    {XBMCVK_BACK, WebRemoteKey::BACK},
    {XBMCVK_BROWSER_BACK, WebRemoteKey::BACK},
    {XBMCVK_PAGEUP, WebRemoteKey::PAGE_UP},
    {XBMCVK_PAGEDOWN, WebRemoteKey::PAGE_DOWN},
    {XBMCVK_RED, WebRemoteKey::RED},
    {XBMCVK_GREEN, WebRemoteKey::GREEN},
    {XBMCVK_YELLOW, WebRemoteKey::YELLOW},
    {XBMCVK_BLUE, WebRemoteKey::BLUE},
    {XBMCVK_PAUSE, WebRemoteKey::PAUSE},
    {XBMCVK_MEDIA_PLAY_PAUSE, WebRemoteKey::PLAY_PAUSE},
    {XBMCVK_MEDIA_STOP, WebRemoteKey::STOP},
    {XBMCVK_MEDIA_FASTFORWARD, WebRemoteKey::FAST_FORWARD},
    {XBMCVK_MEDIA_REWIND, WebRemoteKey::REWIND},
    {XBMCVK_MEDIA_NEXT_TRACK, WebRemoteKey::NEXT},
    {XBMCVK_NEXT, WebRemoteKey::NEXT},
    {XBMCVK_MEDIA_PREV_TRACK, WebRemoteKey::PREVIOUS},
    {XBMCVK_PREVIOUS, WebRemoteKey::PREVIOUS},
    {XBMCVK_CHANNEL_UP, WebRemoteKey::CHANNEL_UP},
    {XBMCVK_CHANNEL_DOWN, WebRemoteKey::CHANNEL_DOWN},
    {XBMCVK_INFO, WebRemoteKey::INFO},
};

struct KeyboardKey
{
  XBMCKey sym;
  WebRemoteKey key;
  bool sentInPlace{false};
};

// The first key of Kodi's keyboard for a key of a remote is the one that stands for it. The
// remote's OK marks a key pages do not know.
constexpr KeyboardKey KEYBOARD_KEYS[] = {
    {XBMCK_LEFT, WebRemoteKey::LEFT},
    {XBMCK_RIGHT, WebRemoteKey::RIGHT},
    {XBMCK_UP, WebRemoteKey::UP},
    {XBMCK_DOWN, WebRemoteKey::DOWN},
    {XBMCK_RETURN, WebRemoteKey::ENTER},
    {XBMCK_KP_ENTER, WebRemoteKey::ENTER},
    {XBMCK_OK, WebRemoteKey::ENTER, true},
    {XBMCK_BACKSPACE, WebRemoteKey::BACK},
    {XBMCK_BROWSER_BACK, WebRemoteKey::BACK},
    {XBMCK_PAGEUP, WebRemoteKey::PAGE_UP},
    {XBMCK_PAGEDOWN, WebRemoteKey::PAGE_DOWN},
    {XBMCK_0, WebRemoteKey::DIGIT_0},
    {XBMCK_1, WebRemoteKey::DIGIT_1},
    {XBMCK_2, WebRemoteKey::DIGIT_2},
    {XBMCK_3, WebRemoteKey::DIGIT_3},
    {XBMCK_4, WebRemoteKey::DIGIT_4},
    {XBMCK_5, WebRemoteKey::DIGIT_5},
    {XBMCK_6, WebRemoteKey::DIGIT_6},
    {XBMCK_7, WebRemoteKey::DIGIT_7},
    {XBMCK_8, WebRemoteKey::DIGIT_8},
    {XBMCK_9, WebRemoteKey::DIGIT_9},
    {XBMCK_RED, WebRemoteKey::RED},
    {XBMCK_GREEN, WebRemoteKey::GREEN},
    {XBMCK_YELLOW, WebRemoteKey::YELLOW},
    {XBMCK_BLUE, WebRemoteKey::BLUE},
    {XBMCK_PLAY, WebRemoteKey::PLAY},
    {XBMCK_PAUSE, WebRemoteKey::PAUSE},
    {XBMCK_MEDIA_PLAY_PAUSE, WebRemoteKey::PLAY_PAUSE},
    {XBMCK_MEDIA_STOP, WebRemoteKey::STOP},
    {XBMCK_STOP, WebRemoteKey::STOP},
    {XBMCK_MEDIA_FASTFORWARD, WebRemoteKey::FAST_FORWARD},
    {XBMCK_MEDIA_REWIND, WebRemoteKey::REWIND},
    {XBMCK_MEDIA_NEXT_TRACK, WebRemoteKey::NEXT},
    {XBMCK_NEXT, WebRemoteKey::NEXT},
    {XBMCK_MEDIA_PREV_TRACK, WebRemoteKey::PREVIOUS},
    {XBMCK_PREVIOUS, WebRemoteKey::PREVIOUS},
    {XBMCK_CHANNEL_UP, WebRemoteKey::CHANNEL_UP},
    {XBMCK_CHANNEL_DOWN, WebRemoteKey::CHANNEL_DOWN},
    {XBMCK_INFO, WebRemoteKey::INFO},
};

// A key pressed with these, or held for Kodi's long press, does something of Kodi's own.
constexpr unsigned int KODI_MODIFIERS =
    CKey::MODIFIER_CTRL | CKey::MODIFIER_SHIFT | CKey::MODIFIER_ALT | CKey::MODIFIER_RALT |
    CKey::MODIFIER_SUPER | CKey::MODIFIER_META | CKey::MODIFIER_LONG;

// The modifiers take the bits from Ctrl's up.
constexpr unsigned int BUTTON_MASK = CKey::MODIFIER_CTRL - 1;

template<typename T, size_t N>
std::optional<WebRemoteKey> Find(const std::pair<T, WebRemoteKey> (&table)[N], T value)
{
  for (const auto& [entry, key] : table)
  {
    if (entry == value)
      return key;
  }
  return {};
}

std::optional<WebRemoteKey> KeyOfDigit(unsigned int digit)
{
  if (digit > 9)
    return {};
  return static_cast<WebRemoteKey>(static_cast<unsigned int>(WebRemoteKey::DIGIT_0) + digit);
}

std::optional<WebRemoteKey> KeyOfButton(unsigned int buttonCode)
{
  if (buttonCode & KODI_MODIFIERS)
    return {};

  const unsigned int button = buttonCode & BUTTON_MASK;
  if (CKey(button, 0u).IsIRRemote())
    return Find(REMOTE_BUTTON_KEYS, button);

  if (button < KEY_VKEY || button > KEY_VKEY_MAX)
    return {};

  const unsigned int vkey = button & KEY_VKEY_MASK;
  if (vkey >= XBMCVK_0 && vkey <= XBMCVK_9)
    return KeyOfDigit(vkey - XBMCVK_0);
  if (vkey >= XBMCVK_NUMPAD0 && vkey <= XBMCVK_NUMPAD9)
    return KeyOfDigit(vkey - XBMCVK_NUMPAD0);
  return Find(KEYBOARD_VKEY_KEYS, vkey);
}
} // unnamed namespace

std::optional<WebRemoteKey> KODI::WEB::WebRemoteKeyOfActionId(int id)
{
  if (id >= REMOTE_0 && id <= REMOTE_9)
    return KeyOfDigit(static_cast<unsigned int>(id - REMOTE_0));
  return Find(ACTION_KEYS, id);
}

std::optional<WebRemoteKey> KODI::WEB::WebRemoteKeyFor(const CAction& action)
{
  if (!action.IsFromInput())
    return {};

  const std::optional<WebRemoteKey> ofAction = WebRemoteKeyOfActionId(action.GetID());
  const std::optional<WebRemoteKey> ofButton =
      action.HasKeyButtonCode() ? KeyOfButton(action.GetButtonCode()) : std::nullopt;
  return ofButton ? ofButton : ofAction;
}

std::optional<WebRemoteKey> KODI::WEB::WebRemoteKeyFor(XBMCKey key)
{
  const auto entry = std::ranges::find(KEYBOARD_KEYS, key, &KeyboardKey::sym);
  return entry != std::end(KEYBOARD_KEYS) ? std::optional(entry->key) : std::nullopt;
}

std::optional<WebRemoteKey> KODI::WEB::WebRemoteKeyInPlaceOf(XBMCKey key)
{
  const auto entry = std::ranges::find(KEYBOARD_KEYS, key, &KeyboardKey::sym);
  return entry != std::end(KEYBOARD_KEYS) && entry->sentInPlace ? std::optional(entry->key)
                                                                : std::nullopt;
}

WebKey KODI::WEB::WebKeyFor(WebRemoteKey key)
{
  WebKey webKey;
  const auto entry = std::ranges::find(KEYBOARD_KEYS, key, &KeyboardKey::key);
  if (entry != std::end(KEYBOARD_KEYS))
    webKey.keysym.sym = entry->sym;
  // the digit keys of Kodi's keyboard are their characters
  if (key >= WebRemoteKey::DIGIT_0 && key <= WebRemoteKey::DIGIT_9)
    webKey.keysym.unicode = static_cast<uint16_t>(webKey.keysym.sym);
  webKey.code = static_cast<int>(webKey.keysym.sym);
  return webKey;
}

std::string_view KODI::WEB::WebRemoteKeyDomKey(WebRemoteKey key)
{
  switch (key)
  {
    case WebRemoteKey::LEFT:
      return "ArrowLeft";
    case WebRemoteKey::RIGHT:
      return "ArrowRight";
    case WebRemoteKey::UP:
      return "ArrowUp";
    case WebRemoteKey::DOWN:
      return "ArrowDown";
    case WebRemoteKey::ENTER:
      return "Enter";
    case WebRemoteKey::BACK:
      return "BrowserBack";
    case WebRemoteKey::PAGE_UP:
      return "PageUp";
    case WebRemoteKey::PAGE_DOWN:
      return "PageDown";
    case WebRemoteKey::DIGIT_0:
      return "0";
    case WebRemoteKey::DIGIT_1:
      return "1";
    case WebRemoteKey::DIGIT_2:
      return "2";
    case WebRemoteKey::DIGIT_3:
      return "3";
    case WebRemoteKey::DIGIT_4:
      return "4";
    case WebRemoteKey::DIGIT_5:
      return "5";
    case WebRemoteKey::DIGIT_6:
      return "6";
    case WebRemoteKey::DIGIT_7:
      return "7";
    case WebRemoteKey::DIGIT_8:
      return "8";
    case WebRemoteKey::DIGIT_9:
      return "9";
    case WebRemoteKey::RED:
      return "ColorF0Red";
    case WebRemoteKey::GREEN:
      return "ColorF1Green";
    case WebRemoteKey::YELLOW:
      return "ColorF2Yellow";
    case WebRemoteKey::BLUE:
      return "ColorF3Blue";
    case WebRemoteKey::PLAY:
      return "MediaPlay";
    case WebRemoteKey::PAUSE:
      return "MediaPause";
    case WebRemoteKey::PLAY_PAUSE:
      return "MediaPlayPause";
    case WebRemoteKey::STOP:
      return "MediaStop";
    case WebRemoteKey::FAST_FORWARD:
      return "MediaFastForward";
    case WebRemoteKey::REWIND:
      return "MediaRewind";
    case WebRemoteKey::NEXT:
      return "MediaTrackNext";
    case WebRemoteKey::PREVIOUS:
      return "MediaTrackPrevious";
    case WebRemoteKey::CHANNEL_UP:
      return "ChannelUp";
    case WebRemoteKey::CHANNEL_DOWN:
      return "ChannelDown";
    case WebRemoteKey::INFO:
      return "Info";
  }
  return {};
}

std::string_view KODI::WEB::WebRemoteKeyDomCode(WebRemoteKey key)
{
  switch (key)
  {
    case WebRemoteKey::LEFT:
      return "ArrowLeft";
    case WebRemoteKey::RIGHT:
      return "ArrowRight";
    case WebRemoteKey::UP:
      return "ArrowUp";
    case WebRemoteKey::DOWN:
      return "ArrowDown";
    case WebRemoteKey::ENTER:
      return "Enter";
    case WebRemoteKey::BACK:
      return "BrowserBack";
    case WebRemoteKey::PAGE_UP:
      return "PageUp";
    case WebRemoteKey::PAGE_DOWN:
      return "PageDown";
    case WebRemoteKey::DIGIT_0:
      return "Digit0";
    case WebRemoteKey::DIGIT_1:
      return "Digit1";
    case WebRemoteKey::DIGIT_2:
      return "Digit2";
    case WebRemoteKey::DIGIT_3:
      return "Digit3";
    case WebRemoteKey::DIGIT_4:
      return "Digit4";
    case WebRemoteKey::DIGIT_5:
      return "Digit5";
    case WebRemoteKey::DIGIT_6:
      return "Digit6";
    case WebRemoteKey::DIGIT_7:
      return "Digit7";
    case WebRemoteKey::DIGIT_8:
      return "Digit8";
    case WebRemoteKey::DIGIT_9:
      return "Digit9";
    case WebRemoteKey::PLAY:
      return "MediaPlay";
    case WebRemoteKey::PAUSE:
      return "MediaPause";
    case WebRemoteKey::PLAY_PAUSE:
      return "MediaPlayPause";
    case WebRemoteKey::STOP:
      return "MediaStop";
    case WebRemoteKey::FAST_FORWARD:
      return "MediaFastForward";
    case WebRemoteKey::REWIND:
      return "MediaRewind";
    case WebRemoteKey::NEXT:
      return "MediaTrackNext";
    case WebRemoteKey::PREVIOUS:
      return "MediaTrackPrevious";
    case WebRemoteKey::RED:
    case WebRemoteKey::GREEN:
    case WebRemoteKey::YELLOW:
    case WebRemoteKey::BLUE:
    case WebRemoteKey::CHANNEL_UP:
    case WebRemoteKey::CHANNEL_DOWN:
    case WebRemoteKey::INFO:
      return {};
  }
  return {};
}

#if defined(TARGET_LINUX)
// Keymaps take KEY_PAUSE and KEY_STOP for the keyboard's Pause and Cancel keys and the CD player
// codes for the media keys; KEY_NEXT and KEY_PREVIOUS have no symbols, hence the song codes.
uint32_t KODI::WEB::WebRemoteKeyInputCode(WebRemoteKey key)
{
  switch (key)
  {
    case WebRemoteKey::LEFT:
      return KEY_LEFT;
    case WebRemoteKey::RIGHT:
      return KEY_RIGHT;
    case WebRemoteKey::UP:
      return KEY_UP;
    case WebRemoteKey::DOWN:
      return KEY_DOWN;
    case WebRemoteKey::ENTER:
      return KEY_ENTER;
    case WebRemoteKey::BACK:
      return KEY_BACK;
    case WebRemoteKey::PAGE_UP:
      return KEY_PAGEUP;
    case WebRemoteKey::PAGE_DOWN:
      return KEY_PAGEDOWN;
    case WebRemoteKey::DIGIT_0:
      return KEY_0;
    case WebRemoteKey::DIGIT_1:
    case WebRemoteKey::DIGIT_2:
    case WebRemoteKey::DIGIT_3:
    case WebRemoteKey::DIGIT_4:
    case WebRemoteKey::DIGIT_5:
    case WebRemoteKey::DIGIT_6:
    case WebRemoteKey::DIGIT_7:
    case WebRemoteKey::DIGIT_8:
    case WebRemoteKey::DIGIT_9:
      return KEY_1 + static_cast<uint32_t>(key) - static_cast<uint32_t>(WebRemoteKey::DIGIT_1);
    case WebRemoteKey::RED:
      return KEY_RED;
    case WebRemoteKey::GREEN:
      return KEY_GREEN;
    case WebRemoteKey::YELLOW:
      return KEY_YELLOW;
    case WebRemoteKey::BLUE:
      return KEY_BLUE;
    case WebRemoteKey::PLAY:
      return KEY_PLAY;
    case WebRemoteKey::PAUSE:
      return KEY_PAUSECD;
    case WebRemoteKey::PLAY_PAUSE:
      return KEY_PLAYPAUSE;
    case WebRemoteKey::STOP:
      return KEY_STOPCD;
    case WebRemoteKey::FAST_FORWARD:
      return KEY_FASTFORWARD;
    case WebRemoteKey::REWIND:
      return KEY_REWIND;
    case WebRemoteKey::NEXT:
      return KEY_NEXTSONG;
    case WebRemoteKey::PREVIOUS:
      return KEY_PREVIOUSSONG;
    case WebRemoteKey::CHANNEL_UP:
      return KEY_CHANNELUP;
    case WebRemoteKey::CHANNEL_DOWN:
      return KEY_CHANNELDOWN;
    case WebRemoteKey::INFO:
      return KEY_INFO;
  }
  return KEY_RESERVED;
}
#endif
