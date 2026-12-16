/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "settings/dialogs/GUIDialogContentSettings.h"
#include "video/VideoInfoScanner.h"

#include <climits>

#include <gtest/gtest.h>

using ADDON::ContentType;
using KODI::VIDEO::SScanSettings;

// Unlike one of movies
TEST(TestGUIDialogContentSettings, ANewSourceOfTvShowsIsNotScannedRecursively)
{
  CGUIDialogContentSettings dialog;
  dialog.SetContent(ContentType::NONE);
  dialog.SetScanSettings(SScanSettings{});
  EXPECT_TRUE(dialog.GetScanRecursive());

  dialog.SetContent(ContentType::TVSHOWS);

  EXPECT_FALSE(dialog.GetRecursiveTvShows());
  EXPECT_EQ(0, dialog.GetTvShowLevels());
}

TEST(TestGUIDialogContentSettings, ASourceOfTvShowsIsShownAsItWasSet)
{
  CGUIDialogContentSettings dialog;
  dialog.SetContent(ContentType::TVSHOWS);
  SScanSettings settings;
  settings.recurse = 2;
  dialog.SetScanSettings(settings);
  EXPECT_FALSE(dialog.GetRecursiveTvShows());
  EXPECT_EQ(2, dialog.GetTvShowLevels());

  settings.recurse = INT_MAX;
  settings.m_recursiveTvShows = true;
  dialog.SetScanSettings(settings);
  EXPECT_TRUE(dialog.GetRecursiveTvShows());
  EXPECT_EQ(0, dialog.GetTvShowLevels());
}
