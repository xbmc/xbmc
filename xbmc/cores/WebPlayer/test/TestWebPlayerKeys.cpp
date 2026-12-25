/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/WebPlayerDefs.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/XBMC_keysym.h"
#include "input/keyboard/XBMC_keytable.h"
#include "input/keymaps/ButtonTranslator.h"
#include "input/keymaps/keyboard/KeyIDs.h"
#include "web/IWebKeyPolicy.h"
#include "web/WebKeyRouter.h"
#include "web/WebRemoteKeys.h"

#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI;
using namespace KODI::WEB;
using namespace KEYMAP;

namespace
{
// kodi-test runs no input manager, so the policy looks the key's actions up in the web window's
// keymaps and leaves the decision to the web player
class CWebWindowKeyPolicy : public IWebKeyPolicy
{
public:
  explicit CWebWindowKeyPolicy(CButtonTranslator& translator) : m_translator(translator) {}

  bool KodiTakesKeys() const override { return false; }
  bool PageWantsKey(const WebKey& key) const override { return !IsKodiKey(key.keysym); }
  bool PageHasTextFocus() const override { return false; }
  bool KeepsPress(const WebKey&, bool) const override { return false; }
  void OnKeyHeld(const WebKey&) override {}
  bool DeliverKey(const WebKey& key, bool down, bool keptPress) override
  {
    m_delivered.emplace_back(key.code, down, keptPress);
    return false;
  }

  std::vector<std::tuple<int, bool, bool>> m_delivered;

private:
  bool IsKodiKey(const XBMC_keysym& keysym) const
  {
    KODI::KEYBOARD::XBMCKEYTABLE entry{};
    const bool found = KEYBOARD::KeyTable::LookupSym(keysym.sym, &entry);
    const CKey key(found ? KEY_VKEY | entry.vkey : KEY_INVALID);
    return KodiKeepsKey(keysym, m_translator.GetAction(WINDOW_FULLSCREEN_WEB, key, false).GetID(),
                        m_translator.GetAction(WINDOW_FULLSCREEN_WEB, key, true).GetID());
  }

  CButtonTranslator& m_translator;
};

CAction RemoteAction(CButtonTranslator& translator, const std::string& name)
{
  const CKey key(CButtonTranslator::TranslateString("R1", name));
  CAction action = translator.GetAction(WINDOW_FULLSCREEN_WEB, key);
  action.SetFromInput(true);
  return action;
}

uint16_t KeyboardSym(const std::string& name)
{
  KODI::KEYBOARD::XBMCKEYTABLE entry{};
  EXPECT_TRUE(KEYBOARD::KeyTable::LookupName(name, &entry)) << "key " << name;
  return entry.sym;
}

WebKey KeyboardKey(const std::string& name)
{
  const uint16_t sym = KeyboardSym(name);
  WebKey key;
  key.code = sym;
  key.keysym.sym = static_cast<XBMCKey>(sym);
  return key;
}

using SentKeys = std::vector<std::pair<WebRemoteKey, bool>>;

// The keys the keymaps of the web window leave to Kodi, by the names of remote.xml and
// keyboard.xml
const std::vector<std::string> KEPT_REMOTE_KEYS = {
    "menu",       "contentsmenu", "rootmenu", // the OSD of the web window
    "volumeplus", "volumeminus",  "mute", // the volume of Kodi
};

const std::vector<std::string> KEPT_KEYBOARD_KEYS = {
    "escape",    "menu", // the OSD of the web window
    "volume_up", "volume_down", "volume_mute", // the volume of Kodi
};

// The keys the keymaps of the web window leave to the page, by the names of remote.xml and
// keyboard.xml
struct PageKey
{
  std::string remoteName;
  std::string keyboardName;
};

const std::vector<PageKey> PAGE_KEYS = {
    {"stop", "stop"},           {"back", "backspace"},       {"", "pageup"},
    {"", "pagedown"},           {"pageplus", "channel_up"},  {"pageminus", "channel_down"},
    {"skipplus", "next_track"}, {"skipminus", "prev_track"}, {"info", "info"},
};

// The keys the action path takes from the button that produced them, the keys the keyboard
// path sends
const std::vector<PageKey> BUTTON_KEYS = {
    {"pageplus", "channel_up"}, {"pageminus", "channel_down"},
    {"skipplus", "next_track"}, {"skipminus", "prev_track"},
    {"info", "info"},
};
} // unnamed namespace

class TestWebPlayerWindowKeys : public ::testing::Test
{
protected:
  void SetUp() override { ASSERT_TRUE(m_translator.Load()); }

  CButtonTranslator m_translator;
};

TEST_F(TestWebPlayerWindowKeys, TheWebWindowKeepsTheRemoteKeysOfItsKeymap)
{
  CWebWindowKeyPolicy policy(m_translator);
  CWebKeyRouter router(policy);
  SentKeys sent;
  const auto sendKey = [&sent](WebRemoteKey key, bool down) { sent.emplace_back(key, down); };

  for (const std::string& name : KEPT_REMOTE_KEYS)
  {
    const CAction action = RemoteAction(m_translator, name);
    EXPECT_FALSE(router.OnRemoteAction(action, sendKey)) << "key " << name;
  }
  EXPECT_TRUE(sent.empty());
}

TEST_F(TestWebPlayerWindowKeys, TheWebWindowKeepsTheKeyboardKeysOfItsKeymap)
{
  CWebWindowKeyPolicy policy(m_translator);
  CWebKeyRouter router(policy);

  for (const std::string& name : KEPT_KEYBOARD_KEYS)
  {
    const WebKey key = KeyboardKey(name);
    EXPECT_EQ(router.OnKey(key, true, false), WebKeyTarget::KODI) << "key " << name;
    EXPECT_EQ(router.OnKey(key, false, false), WebKeyTarget::KODI) << "key " << name;
  }
}

TEST_F(TestWebPlayerWindowKeys, TheWebWindowLeavesTheRemoteKeysToThePage)
{
  CWebWindowKeyPolicy policy(m_translator);
  CWebKeyRouter router(policy);
  SentKeys sent;
  const auto sendKey = [&sent](WebRemoteKey key, bool down) { sent.emplace_back(key, down); };

  for (const PageKey& pageKey : PAGE_KEYS)
  {
    if (pageKey.remoteName.empty())
      continue;
    const CAction action = RemoteAction(m_translator, pageKey.remoteName);
    sent.clear();
    EXPECT_TRUE(router.OnRemoteAction(action, sendKey)) << "key " << pageKey.remoteName;
    ASSERT_EQ(sent.size(), 2u) << "key " << pageKey.remoteName;
    EXPECT_EQ(sent[0].first, sent[1].first) << "key " << pageKey.remoteName;
    EXPECT_TRUE(sent[0].second) << "key " << pageKey.remoteName;
    EXPECT_FALSE(sent[1].second) << "key " << pageKey.remoteName;
  }
}

TEST_F(TestWebPlayerWindowKeys, TheWebWindowLeavesTheKeyboardKeysToThePage)
{
  CWebWindowKeyPolicy policy(m_translator);
  CWebKeyRouter router(policy);

  for (const PageKey& pageKey : PAGE_KEYS)
  {
    const WebKey key = KeyboardKey(pageKey.keyboardName);
    EXPECT_EQ(router.OnKey(key, true, false), WebKeyTarget::PAGE) << "key " << pageKey.keyboardName;
    EXPECT_EQ(router.OnKey(key, false, false), WebKeyTarget::PAGE)
        << "key " << pageKey.keyboardName;
  }
}

// The web player takes the key of the button that produced the action, so the action path
// sends the page the key the keyboard path sends
TEST_F(TestWebPlayerWindowKeys, TheActionPathSendsTheKeyTheKeyboardPathSends)
{
  CWebWindowKeyPolicy policy(m_translator);
  CWebKeyRouter router(policy);
  SentKeys sent;
  const auto sendKey = [&sent](WebRemoteKey key, bool down) { sent.emplace_back(key, down); };

  for (const PageKey& pageKey : BUTTON_KEYS)
  {
    const CAction action = RemoteAction(m_translator, pageKey.remoteName);
    const WebRemoteKey key =
        WebRemoteKeyFor(static_cast<XBMCKey>(KeyboardSym(pageKey.keyboardName))).value();
    const SentKeys expected = {{key, true}, {key, false}};
    sent.clear();
    EXPECT_TRUE(router.OnRemoteAction(action, sendKey)) << "key " << pageKey.remoteName;
    EXPECT_EQ(sent, expected) << "key " << pageKey.remoteName;
  }
}

TEST_F(TestWebPlayerWindowKeys, TheKeyboardPathSendsTheKeysOfTheButtons)
{
  CWebWindowKeyPolicy policy(m_translator);
  CWebKeyRouter router(policy);

  for (const PageKey& pageKey : BUTTON_KEYS)
  {
    const WebKey key = KeyboardKey(pageKey.keyboardName);
    policy.m_delivered.clear();
    EXPECT_EQ(router.OnKey(key, true, false), WebKeyTarget::PAGE) << "key " << pageKey.keyboardName;
    EXPECT_EQ(router.OnKey(key, false, false), WebKeyTarget::PAGE)
        << "key " << pageKey.keyboardName;
    const std::vector<std::tuple<int, bool, bool>> delivered = {{key.code, true, false}};
    EXPECT_EQ(policy.m_delivered, delivered) << "key " << pageKey.keyboardName;
  }
}
