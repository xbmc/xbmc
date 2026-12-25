/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/guiinfo/PlayerGUIInfo.h"

#include <gtest/gtest.h>

using namespace KODI::GUILIB::GUIINFO;

TEST(TestPlayerGUIInfo, AnswersNoWebVideoWhileNoWebPlayerPlays)
{
  CGUIInfoManager infoManager;
  const int webVideo = infoManager.TranslateString("Player.HasWebVideo");
  EXPECT_EQ(webVideo, PLAYER_HAS_WEB_VIDEO);

  CPlayerGUIInfo playerInfo;
  const CFileItem item;
  bool value = true;
  EXPECT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webVideo)));
  EXPECT_FALSE(value);
}
