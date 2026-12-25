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
