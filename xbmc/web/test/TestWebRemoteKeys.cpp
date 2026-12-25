/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/XBMC_vkeys.h"
#include "input/keymaps/keyboard/KeyIDs.h"
#include "input/keymaps/remote/IRRemoteIDs.h"
#include "web/WebRemoteKeys.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#if defined(TARGET_LINUX)
#include <linux/input-event-codes.h>
#endif

using namespace KODI::WEB;

namespace
{
struct ActionCase
{
  std::string name;
  int action;
  unsigned int button;
  std::optional<WebRemoteKey> expected;
};

void PrintTo(const ActionCase& actionCase, std::ostream* os)
{
  *os << actionCase.name;
}

constexpr unsigned int KEYBOARD_LEFT = KEY_VKEY | XBMCVK_LEFT;
constexpr unsigned int KEYBOARD_NUMPAD5 = KEY_VKEY | XBMCVK_NUMPAD5;
constexpr unsigned int CAPS_LOCKED_LEFT = KEYBOARD_LEFT | CKey::MODIFIER_CAPSLOCK;
constexpr unsigned int CTRL_LEFT = KEYBOARD_LEFT | CKey::MODIFIER_CTRL;
constexpr unsigned int HELD_SELECT = XINPUT_IR_REMOTE_SELECT | CKey::MODIFIER_LONG;

const std::vector<ActionCase> ACTION_CASES = {
    {"MoveLeft", ACTION_MOVE_LEFT, 0, WebRemoteKey::LEFT},
    {"Number7", REMOTE_7, 0, WebRemoteKey::DIGIT_7},
    {"Green", ACTION_TELETEXT_GREEN, 0, WebRemoteKey::GREEN},
    {"Back", ACTION_NAV_BACK, 0, WebRemoteKey::BACK},
    {"StepBackOfTheRemotesLeft", ACTION_STEP_BACK, XINPUT_IR_REMOTE_LEFT, WebRemoteKey::LEFT},
    {"OsdOfTheRemotesSelect", ACTION_SHOW_OSD, XINPUT_IR_REMOTE_SELECT, WebRemoteKey::ENTER},
    {"BuiltinOfTheRemotesRed", ACTION_BUILT_IN_FUNCTION, XINPUT_IR_REMOTE_RED, WebRemoteKey::RED},
    {"JumpSmsOfTheRemotes2", ACTION_JUMP_SMS2, XINPUT_IR_REMOTE_2, WebRemoteKey::DIGIT_2},
    {"RedOfTheRemotesTitle", ACTION_TELETEXT_RED, XINPUT_IR_REMOTE_TITLE, WebRemoteKey::RED},
    {"StepBackOfTheKeyboardsLeft", ACTION_STEP_BACK, KEYBOARD_LEFT, WebRemoteKey::LEFT},
    {"NumpadDigit", ACTION_NONE, KEYBOARD_NUMPAD5, WebRemoteKey::DIGIT_5},
    {"KeyWithALockOn", ACTION_STEP_BACK, CAPS_LOCKED_LEFT, WebRemoteKey::LEFT},
    {"KeyCombination", ACTION_STEP_BACK, CTRL_LEFT, {}},
    {"LongPress", ACTION_CONTEXT_MENU, HELD_SELECT, {}},
    {"ActionWithoutButton", ACTION_SHOW_OSD, 0, {}},
    {"VolumeOfTheRemote", ACTION_VOLUME_UP, XINPUT_IR_REMOTE_VOLUME_PLUS, {}},
    {"GamepadButton", ACTION_STEP_BACK, KEY_BUTTON_DPAD_LEFT, {}},
};

struct RebindingCase
{
  std::string name;
  int action;
  unsigned int button;
  WebRemoteKey ofButton;
};

void PrintTo(const RebindingCase& rebindingCase, std::ostream* os)
{
  *os << rebindingCase.name;
}

const std::vector<RebindingCase> REBINDING_CASES = {
    {"StopOfTheRemotesRed", ACTION_STOP, XINPUT_IR_REMOTE_RED, WebRemoteKey::RED},
    {"LeftOfTheRemotesBlue", ACTION_MOVE_LEFT, XINPUT_IR_REMOTE_BLUE, WebRemoteKey::BLUE},
    {"PauseOfTheKeyboardsRed", ACTION_PAUSE, KEY_VKEY | XBMCVK_RED, WebRemoteKey::RED},
    {"Number3OfTheRemotesGreen", REMOTE_3, XINPUT_IR_REMOTE_GREEN, WebRemoteKey::GREEN},
};

CAction InputAction(int id, unsigned int button)
{
  CAction action(id, "", CKey(button));
  action.SetFromInput(true);
  return action;
}

class TestWebRemoteKeys : public ::testing::TestWithParam<ActionCase>
{
};

class TestWebRemoteKeysRebinding : public ::testing::TestWithParam<RebindingCase>
{
};
} // unnamed namespace

TEST_P(TestWebRemoteKeys, FindsTheKeyOfAnAction)
{
  const ActionCase& actionCase = GetParam();
  EXPECT_EQ(WebRemoteKeyFor(InputAction(actionCase.action, actionCase.button)),
            actionCase.expected);
}

INSTANTIATE_TEST_SUITE_P(WebRemoteKeys,
                         TestWebRemoteKeys,
                         ::testing::ValuesIn(ACTION_CASES),
                         [](const auto& info) { return info.param.name; });

TEST_P(TestWebRemoteKeysRebinding, TakesTheKeyOfTheButton)
{
  const RebindingCase& rebindingCase = GetParam();
  EXPECT_EQ(WebRemoteKeyFor(InputAction(rebindingCase.action, rebindingCase.button)),
            rebindingCase.ofButton);
}

INSTANTIATE_TEST_SUITE_P(WebRemoteKeys,
                         TestWebRemoteKeysRebinding,
                         ::testing::ValuesIn(REBINDING_CASES),
                         [](const auto& info) { return info.param.name; });

TEST(TestWebRemoteKeysOrigin, AnActionKodiRaisesItselfStandsForNoKey)
{
  for (const int id : {ACTION_STOP, ACTION_PAUSE, ACTION_PLAYER_PLAY, ACTION_MOVE_LEFT, REMOTE_7})
  {
    const CAction own(id);
    EXPECT_EQ(WebRemoteKeyFor(own), std::nullopt) << "action " << id;
  }
  const CAction ownOfAButton(ACTION_STEP_BACK, "", CKey(XINPUT_IR_REMOTE_LEFT));
  EXPECT_EQ(WebRemoteKeyFor(ownOfAButton), std::nullopt);
}

TEST(TestWebRemoteKeysOrigin, TheStopOfAnInputStandsForTheStopKey)
{
  CAction stop(ACTION_STOP);
  stop.SetFromInput(true);
  EXPECT_EQ(WebRemoteKeyFor(stop), WebRemoteKey::STOP);
}

TEST(TestWebRemoteKeysOrigin, TheButtonOfACustomControllerStandsForNoKey)
{
  CAction custom(ACTION_BUILT_IN_FUNCTION, 1.0f, 0.0f, "", 0, XINPUT_IR_REMOTE_UP);
  custom.SetFromInput(true);
  EXPECT_FALSE(custom.HasKeyButtonCode());
  EXPECT_EQ(WebRemoteKeyFor(custom), std::nullopt);
  EXPECT_EQ(WebRemoteKeyFor(InputAction(ACTION_BUILT_IN_FUNCTION, XINPUT_IR_REMOTE_UP)),
            WebRemoteKey::UP);
}

TEST(TestWebRemoteKeysOrigin, ACopyOfAnActionKeepsTheKeyOfItsButton)
{
  const CAction input = InputAction(ACTION_STEP_BACK, XINPUT_IR_REMOTE_LEFT);
  const CAction copy(input);
  CAction assigned;
  assigned = input;
  EXPECT_TRUE(copy.HasKeyButtonCode());
  EXPECT_TRUE(assigned.HasKeyButtonCode());
  EXPECT_EQ(WebRemoteKeyFor(assigned), WebRemoteKey::LEFT);
}

TEST(TestWebRemoteKeysOrigin, ACopyOfAnActionKeepsItsOrigin)
{
  CAction input(ACTION_STOP);
  input.SetFromInput(true);
  const CAction copy(input);
  CAction assigned;
  assigned = input;
  EXPECT_TRUE(copy.IsFromInput());
  EXPECT_TRUE(assigned.IsFromInput());
  EXPECT_FALSE(CAction(ACTION_STOP).IsFromInput());
}

TEST(TestWebRemoteKeysKeyboard, StandsForAKeyWithKodisKeyboardKey)
{
  const WebKey digit = WebKeyFor(WebRemoteKey::DIGIT_3);
  EXPECT_EQ(digit.keysym.sym, XBMCK_3);
  EXPECT_EQ(digit.keysym.unicode, '3');
  EXPECT_FALSE(digit.combination);
  EXPECT_EQ(WebKeyFor(WebRemoteKey::RED).keysym.sym, XBMCK_RED);
  EXPECT_EQ(WebKeyFor(WebRemoteKey::BACK).keysym.sym, XBMCK_BACKSPACE);
  EXPECT_NE(WebKeyFor(WebRemoteKey::LEFT).code, WebKeyFor(WebRemoteKey::RIGHT).code);
}

TEST(TestWebRemoteKeysKeyboard, GivesEveryRemoteKeyItsKeyboardKey)
{
  const std::vector<std::pair<WebRemoteKey, XBMCKey>> syms = {
      {WebRemoteKey::LEFT, XBMCK_LEFT},
      {WebRemoteKey::RIGHT, XBMCK_RIGHT},
      {WebRemoteKey::UP, XBMCK_UP},
      {WebRemoteKey::DOWN, XBMCK_DOWN},
      {WebRemoteKey::ENTER, XBMCK_RETURN},
      {WebRemoteKey::BACK, XBMCK_BACKSPACE},
      {WebRemoteKey::PAGE_UP, XBMCK_PAGEUP},
      {WebRemoteKey::PAGE_DOWN, XBMCK_PAGEDOWN},
      {WebRemoteKey::DIGIT_0, XBMCK_0},
      {WebRemoteKey::DIGIT_1, XBMCK_1},
      {WebRemoteKey::DIGIT_2, XBMCK_2},
      {WebRemoteKey::DIGIT_3, XBMCK_3},
      {WebRemoteKey::DIGIT_4, XBMCK_4},
      {WebRemoteKey::DIGIT_5, XBMCK_5},
      {WebRemoteKey::DIGIT_6, XBMCK_6},
      {WebRemoteKey::DIGIT_7, XBMCK_7},
      {WebRemoteKey::DIGIT_8, XBMCK_8},
      {WebRemoteKey::DIGIT_9, XBMCK_9},
      {WebRemoteKey::RED, XBMCK_RED},
      {WebRemoteKey::GREEN, XBMCK_GREEN},
      {WebRemoteKey::YELLOW, XBMCK_YELLOW},
      {WebRemoteKey::BLUE, XBMCK_BLUE},
      {WebRemoteKey::PLAY, XBMCK_PLAY},
      {WebRemoteKey::PAUSE, XBMCK_PAUSE},
      {WebRemoteKey::PLAY_PAUSE, XBMCK_MEDIA_PLAY_PAUSE},
      {WebRemoteKey::STOP, XBMCK_MEDIA_STOP},
      {WebRemoteKey::FAST_FORWARD, XBMCK_MEDIA_FASTFORWARD},
      {WebRemoteKey::REWIND, XBMCK_MEDIA_REWIND},
      {WebRemoteKey::NEXT, XBMCK_MEDIA_NEXT_TRACK},
      {WebRemoteKey::PREVIOUS, XBMCK_MEDIA_PREV_TRACK},
      {WebRemoteKey::CHANNEL_UP, XBMCK_CHANNEL_UP},
      {WebRemoteKey::CHANNEL_DOWN, XBMCK_CHANNEL_DOWN},
      {WebRemoteKey::INFO, XBMCK_INFO},
  };
  for (const auto& [key, sym] : syms)
  {
    const WebKey webKey = WebKeyFor(key);
    const bool digit = sym >= XBMCK_0 && sym <= XBMCK_9;
    EXPECT_EQ(webKey.code, static_cast<int>(sym)) << "key " << static_cast<int>(key);
    EXPECT_EQ(webKey.keysym.sym, sym) << "key " << static_cast<int>(key);
    EXPECT_EQ(webKey.keysym.unicode, digit ? sym : 0) << "key " << static_cast<int>(key);
    EXPECT_EQ(webKey.keysym.scancode, 0) << "key " << static_cast<int>(key);
    EXPECT_EQ(webKey.keysym.mod, XBMCKMOD_NONE) << "key " << static_cast<int>(key);
    EXPECT_FALSE(webKey.combination) << "key " << static_cast<int>(key);
    EXPECT_FALSE(webKey.text) << "key " << static_cast<int>(key);
  }
}

TEST(TestWebRemoteKeysKeyboard, StandsForEachRemoteKeyWithAKeyboardKey)
{
  for (int key = static_cast<int>(WebRemoteKey::LEFT); key <= static_cast<int>(WebRemoteKey::INFO);
       ++key)
    EXPECT_NE(WebKeyFor(static_cast<WebRemoteKey>(key)).keysym.sym, XBMCK_UNKNOWN) << "key " << key;
}

TEST(TestWebRemoteKeysKeyboard, FindsTheRemoteKeyOfEveryKeyboardKey)
{
  const std::map<XBMCKey, WebRemoteKey> keys = {
      {XBMCK_LEFT, WebRemoteKey::LEFT},
      {XBMCK_RIGHT, WebRemoteKey::RIGHT},
      {XBMCK_UP, WebRemoteKey::UP},
      {XBMCK_DOWN, WebRemoteKey::DOWN},
      {XBMCK_RETURN, WebRemoteKey::ENTER},
      {XBMCK_KP_ENTER, WebRemoteKey::ENTER},
      {XBMCK_OK, WebRemoteKey::ENTER},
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
  for (int sym = 0; sym <= 0xFFFF; ++sym)
  {
    const auto key = keys.find(static_cast<XBMCKey>(sym));
    EXPECT_EQ(WebRemoteKeyFor(static_cast<XBMCKey>(sym)),
              key != keys.end() ? std::optional(key->second) : std::nullopt)
        << "key " << sym;
  }
  for (const auto& [sym, key] : keys)
    EXPECT_EQ(WebRemoteKeyFor(WebKeyFor(key).keysym.sym), key) << "key " << sym;
}

TEST(TestWebRemoteKeysKeyboard, SendsOnlyTheRemotesOkAsItsRemoteKey)
{
  for (int sym = 0; sym <= 0xFFFF; ++sym)
  {
    EXPECT_EQ(WebRemoteKeyInPlaceOf(static_cast<XBMCKey>(sym)),
              sym == XBMCK_OK ? std::optional(WebRemoteKey::ENTER) : std::nullopt)
        << "key " << sym;
  }
}

namespace
{
std::optional<WebRemoteKey> DigitKey(unsigned int vkey, unsigned int first)
{
  if (vkey < first || vkey > first + 9)
    return {};
  return static_cast<WebRemoteKey>(static_cast<unsigned int>(WebRemoteKey::DIGIT_0) + vkey - first);
}
} // unnamed namespace

TEST(TestWebRemoteKeysOrigin, FindsTheKeyOfEveryAction)
{
  const std::map<int, WebRemoteKey> keys = {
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
      {REMOTE_0, WebRemoteKey::DIGIT_0},
      {REMOTE_1, WebRemoteKey::DIGIT_1},
      {REMOTE_2, WebRemoteKey::DIGIT_2},
      {REMOTE_3, WebRemoteKey::DIGIT_3},
      {REMOTE_4, WebRemoteKey::DIGIT_4},
      {REMOTE_5, WebRemoteKey::DIGIT_5},
      {REMOTE_6, WebRemoteKey::DIGIT_6},
      {REMOTE_7, WebRemoteKey::DIGIT_7},
      {REMOTE_8, WebRemoteKey::DIGIT_8},
      {REMOTE_9, WebRemoteKey::DIGIT_9},
  };
  for (int id = 0; id <= 1100; ++id)
  {
    const auto key = keys.find(id);
    EXPECT_EQ(WebRemoteKeyFor(InputAction(id, 0)),
              key != keys.end() ? std::optional(key->second) : std::nullopt)
        << id;
  }
}

TEST(TestWebRemoteKeysOrigin, FindsTheKeyOfEveryButton)
{
  const std::map<unsigned int, WebRemoteKey> keys = {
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
      {KEY_VKEY | XBMCVK_LEFT, WebRemoteKey::LEFT},
      {KEY_VKEY | XBMCVK_RIGHT, WebRemoteKey::RIGHT},
      {KEY_VKEY | XBMCVK_UP, WebRemoteKey::UP},
      {KEY_VKEY | XBMCVK_DOWN, WebRemoteKey::DOWN},
      {KEY_VKEY | XBMCVK_RETURN, WebRemoteKey::ENTER},
      {KEY_VKEY | XBMCVK_NUMPADENTER, WebRemoteKey::ENTER},
      {KEY_VKEY | XBMCVK_BACK, WebRemoteKey::BACK},
      {KEY_VKEY | XBMCVK_BROWSER_BACK, WebRemoteKey::BACK},
      {KEY_VKEY | XBMCVK_PAGEUP, WebRemoteKey::PAGE_UP},
      {KEY_VKEY | XBMCVK_PAGEDOWN, WebRemoteKey::PAGE_DOWN},
      {KEY_VKEY | XBMCVK_RED, WebRemoteKey::RED},
      {KEY_VKEY | XBMCVK_GREEN, WebRemoteKey::GREEN},
      {KEY_VKEY | XBMCVK_YELLOW, WebRemoteKey::YELLOW},
      {KEY_VKEY | XBMCVK_BLUE, WebRemoteKey::BLUE},
      {KEY_VKEY | XBMCVK_PAUSE, WebRemoteKey::PAUSE},
      {KEY_VKEY | XBMCVK_MEDIA_PLAY_PAUSE, WebRemoteKey::PLAY_PAUSE},
      {KEY_VKEY | XBMCVK_MEDIA_STOP, WebRemoteKey::STOP},
      {KEY_VKEY | XBMCVK_MEDIA_FASTFORWARD, WebRemoteKey::FAST_FORWARD},
      {KEY_VKEY | XBMCVK_MEDIA_REWIND, WebRemoteKey::REWIND},
      {KEY_VKEY | XBMCVK_MEDIA_NEXT_TRACK, WebRemoteKey::NEXT},
      {KEY_VKEY | XBMCVK_NEXT, WebRemoteKey::NEXT},
      {KEY_VKEY | XBMCVK_MEDIA_PREV_TRACK, WebRemoteKey::PREVIOUS},
      {KEY_VKEY | XBMCVK_PREVIOUS, WebRemoteKey::PREVIOUS},
      {KEY_VKEY | XBMCVK_CHANNEL_UP, WebRemoteKey::CHANNEL_UP},
      {KEY_VKEY | XBMCVK_CHANNEL_DOWN, WebRemoteKey::CHANNEL_DOWN},
      {KEY_VKEY | XBMCVK_INFO, WebRemoteKey::INFO},
  };
  for (unsigned int button = 0; button <= 0xFFFF; ++button)
  {
    std::optional<WebRemoteKey> expected;
    const bool vkey = button >= KEY_VKEY && button <= KEY_VKEY_MAX;
    if (const auto key = keys.find(button); key != keys.end())
      expected = key->second;
    else if (vkey && DigitKey(button & KEY_VKEY_MASK, XBMCVK_0))
      expected = DigitKey(button & KEY_VKEY_MASK, XBMCVK_0);
    else if (vkey)
      expected = DigitKey(button & KEY_VKEY_MASK, XBMCVK_NUMPAD0);
    EXPECT_EQ(WebRemoteKeyFor(InputAction(ACTION_NONE, button)), expected)
        << static_cast<int>(button);
  }
}

TEST(TestWebRemoteKeysDom, GivesEveryRemoteKeyItsDomKey)
{
  const std::vector<std::pair<WebRemoteKey, std::string_view>> domKeys = {
      {WebRemoteKey::LEFT, "ArrowLeft"},
      {WebRemoteKey::RIGHT, "ArrowRight"},
      {WebRemoteKey::UP, "ArrowUp"},
      {WebRemoteKey::DOWN, "ArrowDown"},
      {WebRemoteKey::ENTER, "Enter"},
      {WebRemoteKey::BACK, "BrowserBack"},
      {WebRemoteKey::PAGE_UP, "PageUp"},
      {WebRemoteKey::PAGE_DOWN, "PageDown"},
      {WebRemoteKey::DIGIT_0, "0"},
      {WebRemoteKey::DIGIT_1, "1"},
      {WebRemoteKey::DIGIT_2, "2"},
      {WebRemoteKey::DIGIT_3, "3"},
      {WebRemoteKey::DIGIT_4, "4"},
      {WebRemoteKey::DIGIT_5, "5"},
      {WebRemoteKey::DIGIT_6, "6"},
      {WebRemoteKey::DIGIT_7, "7"},
      {WebRemoteKey::DIGIT_8, "8"},
      {WebRemoteKey::DIGIT_9, "9"},
      {WebRemoteKey::RED, "ColorF0Red"},
      {WebRemoteKey::GREEN, "ColorF1Green"},
      {WebRemoteKey::YELLOW, "ColorF2Yellow"},
      {WebRemoteKey::BLUE, "ColorF3Blue"},
      {WebRemoteKey::PLAY, "MediaPlay"},
      {WebRemoteKey::PAUSE, "MediaPause"},
      {WebRemoteKey::PLAY_PAUSE, "MediaPlayPause"},
      {WebRemoteKey::STOP, "MediaStop"},
      {WebRemoteKey::FAST_FORWARD, "MediaFastForward"},
      {WebRemoteKey::REWIND, "MediaRewind"},
      {WebRemoteKey::NEXT, "MediaTrackNext"},
      {WebRemoteKey::PREVIOUS, "MediaTrackPrevious"},
      {WebRemoteKey::CHANNEL_UP, "ChannelUp"},
      {WebRemoteKey::CHANNEL_DOWN, "ChannelDown"},
      {WebRemoteKey::INFO, "Info"},
  };
  for (const auto& [key, value] : domKeys)
    EXPECT_EQ(WebRemoteKeyDomKey(key), value) << "key " << static_cast<int>(key);
}

TEST(TestWebRemoteKeysDom, NamesEachRemoteKeyOnce)
{
  std::set<std::string_view> values;
  for (int key = static_cast<int>(WebRemoteKey::LEFT); key <= static_cast<int>(WebRemoteKey::INFO);
       ++key)
  {
    const std::string_view value = WebRemoteKeyDomKey(static_cast<WebRemoteKey>(key));
    EXPECT_FALSE(value.empty()) << "key " << key;
    values.insert(value);
  }
  EXPECT_EQ(values.size(), 33U);
}

TEST(TestWebRemoteKeysDom, GivesEveryRemoteKeyItsDomCode)
{
  const std::vector<std::pair<WebRemoteKey, std::string_view>> codes = {
      {WebRemoteKey::LEFT, "ArrowLeft"},
      {WebRemoteKey::RIGHT, "ArrowRight"},
      {WebRemoteKey::UP, "ArrowUp"},
      {WebRemoteKey::DOWN, "ArrowDown"},
      {WebRemoteKey::ENTER, "Enter"},
      {WebRemoteKey::BACK, "BrowserBack"},
      {WebRemoteKey::PAGE_UP, "PageUp"},
      {WebRemoteKey::PAGE_DOWN, "PageDown"},
      {WebRemoteKey::DIGIT_0, "Digit0"},
      {WebRemoteKey::DIGIT_1, "Digit1"},
      {WebRemoteKey::DIGIT_2, "Digit2"},
      {WebRemoteKey::DIGIT_3, "Digit3"},
      {WebRemoteKey::DIGIT_4, "Digit4"},
      {WebRemoteKey::DIGIT_5, "Digit5"},
      {WebRemoteKey::DIGIT_6, "Digit6"},
      {WebRemoteKey::DIGIT_7, "Digit7"},
      {WebRemoteKey::DIGIT_8, "Digit8"},
      {WebRemoteKey::DIGIT_9, "Digit9"},
      {WebRemoteKey::RED, ""},
      {WebRemoteKey::GREEN, ""},
      {WebRemoteKey::YELLOW, ""},
      {WebRemoteKey::BLUE, ""},
      {WebRemoteKey::PLAY, "MediaPlay"},
      {WebRemoteKey::PAUSE, "MediaPause"},
      {WebRemoteKey::PLAY_PAUSE, "MediaPlayPause"},
      {WebRemoteKey::STOP, "MediaStop"},
      {WebRemoteKey::FAST_FORWARD, "MediaFastForward"},
      {WebRemoteKey::REWIND, "MediaRewind"},
      {WebRemoteKey::NEXT, "MediaTrackNext"},
      {WebRemoteKey::PREVIOUS, "MediaTrackPrevious"},
      {WebRemoteKey::CHANNEL_UP, ""},
      {WebRemoteKey::CHANNEL_DOWN, ""},
      {WebRemoteKey::INFO, ""},
  };
  for (const auto& [key, code] : codes)
    EXPECT_EQ(WebRemoteKeyDomCode(key), code) << "key " << static_cast<int>(key);
}

#if defined(TARGET_LINUX)
TEST(TestWebRemoteKeysInputCode, GivesEveryRemoteKeyItsInputCode)
{
  const std::vector<std::pair<WebRemoteKey, uint32_t>> codes = {
      {WebRemoteKey::LEFT, KEY_LEFT},
      {WebRemoteKey::RIGHT, KEY_RIGHT},
      {WebRemoteKey::UP, KEY_UP},
      {WebRemoteKey::DOWN, KEY_DOWN},
      {WebRemoteKey::ENTER, KEY_ENTER},
      {WebRemoteKey::BACK, KEY_BACK},
      {WebRemoteKey::PAGE_UP, KEY_PAGEUP},
      {WebRemoteKey::PAGE_DOWN, KEY_PAGEDOWN},
      {WebRemoteKey::DIGIT_0, KEY_0},
      {WebRemoteKey::DIGIT_1, KEY_1},
      {WebRemoteKey::DIGIT_2, KEY_2},
      {WebRemoteKey::DIGIT_3, KEY_3},
      {WebRemoteKey::DIGIT_4, KEY_4},
      {WebRemoteKey::DIGIT_5, KEY_5},
      {WebRemoteKey::DIGIT_6, KEY_6},
      {WebRemoteKey::DIGIT_7, KEY_7},
      {WebRemoteKey::DIGIT_8, KEY_8},
      {WebRemoteKey::DIGIT_9, KEY_9},
      {WebRemoteKey::RED, KEY_RED},
      {WebRemoteKey::GREEN, KEY_GREEN},
      {WebRemoteKey::YELLOW, KEY_YELLOW},
      {WebRemoteKey::BLUE, KEY_BLUE},
      {WebRemoteKey::PLAY, KEY_PLAY},
      {WebRemoteKey::PAUSE, KEY_PAUSECD},
      {WebRemoteKey::PLAY_PAUSE, KEY_PLAYPAUSE},
      {WebRemoteKey::STOP, KEY_STOPCD},
      {WebRemoteKey::FAST_FORWARD, KEY_FASTFORWARD},
      {WebRemoteKey::REWIND, KEY_REWIND},
      {WebRemoteKey::NEXT, KEY_NEXTSONG},
      {WebRemoteKey::PREVIOUS, KEY_PREVIOUSSONG},
      {WebRemoteKey::CHANNEL_UP, KEY_CHANNELUP},
      {WebRemoteKey::CHANNEL_DOWN, KEY_CHANNELDOWN},
      {WebRemoteKey::INFO, KEY_INFO},
  };
  for (const auto& [key, code] : codes)
    EXPECT_EQ(WebRemoteKeyInputCode(key), code) << "key " << static_cast<int>(key);
}
#endif
