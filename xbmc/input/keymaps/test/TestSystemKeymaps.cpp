/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "guilib/WindowIDs.h"
#include "input/WindowTranslator.h"
#include "input/actions/Action.h"
#include "input/keyboard/Key.h"
#include "input/keymaps/ButtonTranslator.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI;
using namespace KEYMAP;

namespace
{
constexpr const char* USER_KEYMAPS = "special://profile/keymaps/";
constexpr const char* USER_KEYMAP = "special://profile/keymaps/testsystemkeymaps.xml";

const std::vector<int> LIVE_TV_AND_RADIO_WINDOWS = {
    WINDOW_FULLSCREEN_LIVETV, WINDOW_FULLSCREEN_LIVETV_PREVIEW, WINDOW_FULLSCREEN_LIVETV_INPUT,
    WINDOW_FULLSCREEN_RADIO,  WINDOW_FULLSCREEN_RADIO_PREVIEW,  WINDOW_FULLSCREEN_RADIO_INPUT};

std::vector<uint32_t> ColourKeys()
{
  std::vector<uint32_t> keys;
  for (const char* map : {"R1", "KB"})
  {
    for (const char* button : {"red", "green", "yellow", "blue"})
      keys.push_back(CButtonTranslator::TranslateString(map, button));
  }
  return keys;
}

bool WriteUserKeymap(const std::string& content)
{
  XFILE::CDirectory::Create(USER_KEYMAPS);
  XFILE::CFile file;
  if (!file.OpenForWrite(USER_KEYMAP, true))
    return false;
  const bool written =
      file.Write(content.data(), content.size()) == static_cast<ssize_t>(content.size());
  file.Close();
  return written;
}
} // namespace

class TestSystemKeymaps : public testing::Test
{
protected:
  void SetUp() override { ASSERT_TRUE(m_translator.Load()); }

  void TearDown() override { XFILE::CFile::Delete(USER_KEYMAP); }

  void ExpectTheActionOfTheFallbackWindow(int window, uint32_t button)
  {
    const int fallback = CWindowTranslator::GetFallbackWindow(window);
    const CAction action = m_translator.GetAction(window, CKey(button));
    const CAction expected = m_translator.GetAction(fallback, CKey(button));
    EXPECT_EQ(action.GetID(), expected.GetID()) << "window " << window << " button " << button;
    EXPECT_EQ(action.GetName(), expected.GetName()) << "window " << window << " button " << button;
  }

  CButtonTranslator m_translator;
};

TEST_F(TestSystemKeymaps, LiveTVAndRadioAddNothingToTheColourKeys)
{
  for (const int window : LIVE_TV_AND_RADIO_WINDOWS)
  {
    for (const uint32_t button : ColourKeys())
      ExpectTheActionOfTheFallbackWindow(window, button);
  }
}

TEST_F(TestSystemKeymaps, LiveTVAndRadioAddNothingToTheKeyboardsW)
{
  const uint32_t w = CButtonTranslator::TranslateString("KB", "w");
  for (const int window : LIVE_TV_AND_RADIO_WINDOWS)
    ExpectTheActionOfTheFallbackWindow(window, w);
}

TEST_F(TestSystemKeymaps, AnActionOfAKeyCarriesItsButtonCode)
{
  for (const uint32_t button : ColourKeys())
  {
    const CAction action = m_translator.GetAction(WINDOW_FULLSCREEN_LIVETV, CKey(button));
    EXPECT_TRUE(action.HasKeyButtonCode()) << "button " << button;
    EXPECT_EQ(action.GetButtonCode(), button);
  }
}

TEST_F(TestSystemKeymaps, UserBindingsOfTheFallbackWindowsApplyInLiveTVAndRadio)
{
  ASSERT_TRUE(WriteUserKeymap("<keymap>"
                              "<global><keyboard><w>Notification(global,w)</w></keyboard></global>"
                              "<FullscreenVideo>"
                              "<remote><red>Notification(video,remote)</red></remote>"
                              "<keyboard><red>Notification(video,keyboard)</red></keyboard>"
                              "</FullscreenVideo>"
                              "<Visualisation>"
                              "<remote><red>Notification(visualisation,remote)</red></remote>"
                              "<keyboard><red>Notification(visualisation,keyboard)</red></keyboard>"
                              "</Visualisation>"
                              "</keymap>"));
  ASSERT_TRUE(m_translator.Load());

  const CKey remoteRed(CButtonTranslator::TranslateString("R1", "red"));
  const CKey keyboardRed(CButtonTranslator::TranslateString("KB", "red"));
  const CKey w(CButtonTranslator::TranslateString("KB", "w"));

  EXPECT_EQ(m_translator.GetAction(WINDOW_FULLSCREEN_LIVETV, remoteRed).GetName(),
            "Notification(video,remote)");
  EXPECT_EQ(m_translator.GetAction(WINDOW_FULLSCREEN_LIVETV, keyboardRed).GetName(),
            "Notification(video,keyboard)");
  EXPECT_EQ(m_translator.GetAction(WINDOW_FULLSCREEN_RADIO, remoteRed).GetName(),
            "Notification(visualisation,remote)");
  EXPECT_EQ(m_translator.GetAction(WINDOW_FULLSCREEN_RADIO, keyboardRed).GetName(),
            "Notification(visualisation,keyboard)");
  EXPECT_EQ(m_translator.GetAction(WINDOW_FULLSCREEN_LIVETV, w).GetName(),
            "Notification(global,w)");
  EXPECT_EQ(m_translator.GetAction(WINDOW_FULLSCREEN_RADIO, w).GetName(), "Notification(global,w)");
}
