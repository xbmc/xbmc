/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "application/ApplicationPlayerCallback.h"
#include "utils/StreamDetails.h"
#include "video/VideoInfoTag.h"

#include <gtest/gtest.h>

using namespace KODI;

// A library item from an add-on keeps the add-on's url as its file and plays what it resolved to
TEST(TestApplicationPlayerCallback, AnAddonLibraryItemHasItsStreamsReportedWhenPlayed)
{
  CFileItem item{"videodb://movies/titles/1", false};
  item.SetDynPath("/videos/movie.mkv");
  CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  tag.m_strFileNameAndPath = "plugin://plugin.video.test/?movie=1";

  tag.m_iDbId = -1;
  EXPECT_FALSE(APPLICATION::ShouldUpdateStreamDetails(item));

  tag.m_iDbId = 1;
  EXPECT_TRUE(APPLICATION::ShouldUpdateStreamDetails(item));

  tag.m_streamDetails.AddStream(new CStreamDetailVideo());
  EXPECT_FALSE(APPLICATION::ShouldUpdateStreamDetails(item));
}
