/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "guilib/test/TestGUIStubs.h"
#include "music/MusicUtils.h"
#include "test/TestUtils.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

TEST(TestMusicUtils, UPnPAndPVREntriesOfAPlaylistAreQueued)
{
  const std::string content{"upnp://server/song/\n"
                            "pvr://channels/radio/All%20channels@-1/0@pvr.test_1.pvr\n"};
  XFILE::CFile* const file{XBMC_CREATETEMPFILE(".m3u8")};
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<ssize_t>(content.size()), file->Write(content.data(), content.size()));
  file->Flush();

  // the busy dialog is looked up when this takes long
  KODI::GUILIB::TEST::CTestWinSystem winSystem;
  CServiceBroker::RegisterWinSystem(&winSystem);
  {
    KODI::GUILIB::TEST::CTestGUIComponent gui;

    CFileItemList queuedItems;
    EXPECT_TRUE(MUSIC_UTILS::GetItemsForPlayList(
        std::make_shared<CFileItem>(XBMC_TEMPFILEPATH(file), false), queuedItems));
    EXPECT_EQ(2, queuedItems.Size());
  }
  CServiceBroker::UnregisterWinSystem();

  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}
