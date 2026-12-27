/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "MediaSource.h"
#include "filesystem/SourcesDirectory.h"
#include "media/MediaSection.h"
#include "utils/ArtTypes.h"
#include "utils/DefaultArt.h"

#include <vector>

#include <gtest/gtest.h>

using KODI::MEDIA::MEDIA_SECTIONS;
using KODI::MEDIA::MediaSection;
using XFILE::CSourcesDirectory;

TEST(TestSourcesDirectory, EverySectionReadsBackFromItsPath)
{
  for (const MediaSection section : MEDIA_SECTIONS)
    EXPECT_EQ(CSourcesDirectory::SectionOf(CSourcesDirectory::PathOf(section)), section);
}

TEST(TestSourcesDirectory, ASectionsPathNamesIt)
{
  EXPECT_EQ(CSourcesDirectory::PathOf(MediaSection::VIDEO), "sources://video/");
  EXPECT_EQ(CSourcesDirectory::PathOf(MediaSection::PROGRAMS), "sources://programs/");
}

TEST(TestSourcesDirectory, AnyOtherPathIsNoSection)
{
  EXPECT_FALSE(CSourcesDirectory::SectionOf("sources://"));
  EXPECT_FALSE(CSourcesDirectory::SectionOf("sources://add/"));
  EXPECT_FALSE(CSourcesDirectory::SectionOf("videodb://movies/"));
  EXPECT_FALSE(CSourcesDirectory::SectionOf("special://video/"));
}

TEST(TestSourcesDirectory, AMappedNetworkDriveGetsTheNetworkIcon)
{
  CMediaSource drive;
  drive.strPath = "Z:\\";
  drive.strName = "Z:";
  drive.m_iDriveType = SourceType::REMOTE;

  CFileItemList items;
  ASSERT_TRUE(CSourcesDirectory{}.GetDirectory(std::vector<CMediaSource>{drive}, items));
  ASSERT_EQ(items.Size(), 1);
  EXPECT_EQ(items[0]->GetArt(KODI::ART::TYPE::ICON), KODI::ART::DEFAULT::NETWORK);
}
