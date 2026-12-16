/*
 *  Copyright (C) 2007-2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// C++ Implementation: CKeyboard

// Comment OUT, if not really debugging!!!:
//#define DEBUG_KEYBOARD_GETCHAR

#include "KeyboardStat.h"

#include "ServiceBroker.h"
#include "input/keyboard/KeyboardTranslator.h"
#include "input/keyboard/KeyboardTypes.h"
#include "input/keyboard/XBMC_keytable.h"
#include "input/keyboard/XBMC_vkeys.h"
#include "input/keymaps/keyboard/KeyIDs.h"
#include "peripherals/Peripherals.h"
#include "peripherals/devices/PeripheralHID.h"
#include "utils/log.h"
#include "windowing/XBMC_events.h"

using namespace KODI;
using namespace KEYBOARD;

bool operator==(const XBMC_keysym& lhs, const XBMC_keysym& rhs)
{
  return lhs.mod == rhs.mod && lhs.scancode == rhs.scancode && lhs.sym == rhs.sym &&
         lhs.unicode == rhs.unicode;
}

CKeyboardStat::CKeyboardStat()
{
  memset(&m_lastKeysym, 0, sizeof(m_lastKeysym));
  m_lastKeyTime = {};
}

void CKeyboardStat::Initialize()
{
}

bool CKeyboardStat::LookupSymAndUnicodePeripherals(XBMC_keysym& keysym,
                                                   uint16_t* key,
                                                   char* unicode)
{
  using namespace PERIPHERALS;

  PeripheralVector hidDevices;
  if (CServiceBroker::GetPeripherals().GetPeripheralsWithFeature(hidDevices, FEATURE_HID))
  {
    for (auto& peripheral : hidDevices)
    {
      std::shared_ptr<CPeripheralHID> hidDevice =
          std::static_pointer_cast<CPeripheralHID>(peripheral);
      if (hidDevice->LookupSymAndUnicode(keysym, key, unicode))
        return true;
    }
  }
  return false;
}

CKey CKeyboardStat::TranslateKey(XBMC_keysym& keysym) const
{
  uint32_t keycode;
  uint16_t vkey;
  wchar_t unicode;
  char ascii;
  uint32_t modifiers;
  uint32_t lockingModifiers;
  std::chrono::milliseconds held;
  XBMCKEYTABLE keytable;

  modifiers = 0;
  if (keysym.mod & XBMCKMOD_CTRL)
    modifiers |= CKey::MODIFIER_CTRL;
  if (keysym.mod & XBMCKMOD_SHIFT)
    modifiers |= CKey::MODIFIER_SHIFT;
  if (keysym.mod & XBMCKMOD_ALT)
    modifiers |= CKey::MODIFIER_ALT;
  if (keysym.mod & XBMCKMOD_SUPER)
    modifiers |= CKey::MODIFIER_SUPER;
  if (keysym.mod & XBMCKMOD_META)
    modifiers |= CKey::MODIFIER_META;

  lockingModifiers = 0;
  if (keysym.mod & XBMCKMOD_NUM)
    lockingModifiers |= CKey::MODIFIER_NUMLOCK;
  if (keysym.mod & XBMCKMOD_CAPS)
    lockingModifiers |= CKey::MODIFIER_CAPSLOCK;
  if (keysym.mod & XBMCKMOD_MODE)
    lockingModifiers |= CKey::MODIFIER_SCROLLLOCK;

  CLog::Log(LOGDEBUG,
            "Keyboard: scancode: {:#02x}, sym: {:#04x} ({}), unicode: {:#04x}, modifier: 0x{:x}",
            keysym.scancode, keysym.sym, CKeyboardTranslator::TranslateKeycode(keysym.sym),
            keysym.unicode, keysym.mod);

  // The keysym.unicode is usually valid, even if it is zero. A zero
  // unicode just means this is a non-printing keypress. The ascii and
  // vkey will be set below.
  keycode = keysym.sym;
  unicode = keysym.unicode;
  ascii = 0;
  vkey = 0;
  held = std::chrono::milliseconds(0);

  // Raw HID Consumer Control usages carry their own key ID and need no
  // translation. Require an empty unicode so characters in the same range
  // (e.g. Hangul syllables on iOS) keep their character handling.
  const bool isConsumerKey =
      keycode >= KEY_HID_CONSUMER && keycode <= KEY_HID_CONSUMER_MAX && keysym.unicode == 0;
  if (isConsumerKey)
  {
    vkey = 0;
    unicode = 0;
  }

  // Start by check whether any of the HID peripherals wants to translate this keypress
  else if (LookupSymAndUnicodePeripherals(keysym, &vkey, &ascii))
  {
    CLog::Log(LOGDEBUG, "{} - keypress translated by a HID peripheral", __FUNCTION__);
  }

  // Continue by trying to match both the sym and unicode. This will identify
  // the majority of keypresses
  else if (KeyTable::LookupSymAndUnicode(keysym.sym, keysym.unicode, &keytable))
  {
    vkey = keytable.vkey;
    ascii = keytable.ascii;
  }

  // If we failed to match the sym and unicode try just the unicode. This
  // will match keys like \ that are on different keys on regional keyboards.
  else if (KeyTable::LookupUnicode(keysym.unicode, &keytable))
  {
    if (keycode == 0)
      keycode = keytable.sym;
    vkey = keytable.vkey;
    ascii = keytable.ascii;
  }

  // If there is still no match try the sym
  else if (KeyTable::LookupSym(keysym.sym, &keytable))
  {
    vkey = keytable.vkey;

    // Occasionally we get non-printing keys that have a non-zero value in
    // the keysym.unicode. Check for this here and replace any rogue unicode
    // values.
    if (keytable.unicode == 0 && unicode != 0)
      unicode = 0;
    else if (keysym.unicode > 32 && keysym.unicode < 128)
      ascii = unicode & 0x7f;
  }

  // The keysym.sym is unknown ...
  else
  {
    if (!vkey && !ascii)
    {
      if (keysym.mod & XBMCKMOD_LSHIFT)
        vkey = 0xa0;
      else if (keysym.mod & XBMCKMOD_RSHIFT)
        vkey = 0xa1;
      else if (keysym.mod & XBMCKMOD_LALT)
        vkey = 0xa4;
      else if (keysym.mod & XBMCKMOD_RALT)
        vkey = 0xa5;
      else if (keysym.mod & XBMCKMOD_LCTRL)
        vkey = 0xa2;
      else if (keysym.mod & XBMCKMOD_RCTRL)
        vkey = 0xa3;
      else if (keysym.unicode > 32 && keysym.unicode < 128)
        // only TRUE ASCII! (Otherwise XBMC crashes! No unicode not even latin 1!)
        ascii = (char)(keysym.unicode & 0xff);
    }
  }

  if (keysym == m_lastKeysym)
  {
    auto now = std::chrono::steady_clock::now();

    held = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastKeyTime);
    if (held.count() > KEY_HOLD_TRESHOLD)
      modifiers |= CKey::MODIFIER_LONG;
  }

  // For all shift-X keys except shift-A to shift-Z and shift-F1 to shift-F24 the
  // shift modifier is ignored. This so that, for example, the * keypress (shift-8)
  // is seen as <asterisk> not <asterisk mod="shift">.
  // The A-Z keys are exempted because shift-A-Z is used for navigation in lists.
  // The function keys are exempted because function keys have no shifted value and
  // the Nyxboard remote uses keys like Shift-F3 for some buttons.
  // Consumer keycodes have no translated unicode or vkey; keep Shift so
  // shifted consumer bindings can match.
  if (modifiers == CKey::MODIFIER_SHIFT && !isConsumerKey)
    if ((unicode < 'A' || unicode > 'Z') && (unicode < 'a' || unicode > 'z') &&
        (vkey < XBMCVK_F1 || vkey > XBMCVK_F24))
      modifiers = 0;

  // Create and return a CKey

  CKey key(keycode, vkey, unicode, ascii, modifiers, lockingModifiers, held.count());

  return key;
}

void CKeyboardStat::ProcessKeyDown(XBMC_keysym& keysym)
{
  if (!(m_lastKeysym == keysym))
  {
    m_lastKeysym = keysym;
    m_lastKeyTime = std::chrono::steady_clock::now();
  }
}

void CKeyboardStat::ProcessKeyUp(void)
{
  memset(&m_lastKeysym, 0, sizeof(m_lastKeysym));
  m_lastKeyTime = {};
}

// Return the key name given a key ID
// Used to make the debug log more intelligible
// The keyId includes the flags for ctrl, alt etc

std::string CKeyboardStat::GetKeyName(uint32_t keyId)
{
  std::string keyName;
  XBMCKEYTABLE keytable;

  keyName.clear();

  // Get modifiers

  if (keyId & CKey::MODIFIER_CTRL)
    keyName.append("ctrl-");
  if (keyId & CKey::MODIFIER_SHIFT)
    keyName.append("shift-");
  if (keyId & CKey::MODIFIER_ALT)
    keyName.append("alt-");
  if (keyId & CKey::MODIFIER_SUPER)
    keyName.append("win-");
  if (keyId & CKey::MODIFIER_META)
    keyName.append("meta-");
  if (keyId & CKey::MODIFIER_LONG)
    keyName.append("long-");

  // Now get the key name
  uint16_t keyCode = static_cast<uint16_t>(keyId);

  if (keyCode == KEY_UNICODE)
    keyName.append(StringUtils::Format("<unicode> ({:#04x})", keyId));
  else if (keyCode == KEY_INVALID)
    keyName.append(StringUtils::Format("<invalid> ({:#04x})", keyId));
  else if (keyCode >= KEY_VKEY && keyCode <= KEY_VKEY_MAX)
  {
    uint16_t vkey = keyCode - KEY_VKEY;
    bool VKeyFound = KeyTable::LookupVKeyName(vkey, &keytable);
    if (VKeyFound)
      keyName.append(keytable.keyname);
    else
      keyName.append(std::to_string(keyCode));
    keyName.append(StringUtils::Format(" ({:#04x})", keyId));
  }
  else if (keyCode < 256)
    // in case this might be an universalremote keyId
    // we also print the possible corresponding obc code
    // so users can easily find it in their universalremote
    // map xml
    keyName.append(StringUtils::Format("{} ({:#02x}, obc{})", keyCode, keyId, 255 - keyCode));
  else
    keyName.append(StringUtils::Format("{} ({:#04x})", keyCode, keyId));

  return keyName;
}
