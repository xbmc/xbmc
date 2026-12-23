/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDTestDisc.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryFactory.h"
#include "filesystem/DiscCache.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/test/TestGUIStubs.h"
#include "utils/StreamDetails.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace XFILE::DVD::TEST;

namespace
{
class TestDVDDirectory : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_previousCache = CServiceBroker::GetDiscCache();
    CServiceBroker::RegisterDiscCache(std::make_shared<CDiscCache>());

    // A movie of 100 minutes, the same again, an extra of 10, and half a second of a logo
    const uint32_t movie{Time(1, 40, 0, 0)};
    m_disc = WriteDisc({{"VIDEO_TS.IFO", VideoManagerIfo(1, {{1, 1}, {1, 2}, {1, 3}, {1, 4}})},
                        {"VTS_01_0.IFO", TitleSetIfo({{{1, 1}}, {{2, 1}}, {{3, 1}}, {{4, 1}}},
                                                     {OneCell(1, 1, movie), OneCell(2, 1, movie),
                                                      OneCell(3, 2, Time(0, 10, 0, 0)),
                                                      OneCell(4, 3, Time(0, 0, 0, 12))})}});
    m_url = URIUtils::GetDiscPath(URIUtils::AddFileToFolder(m_disc, "VIDEO_TS", "VIDEO_TS.IFO"));
  }

  void TearDown() override
  {
    CDirectory::RemoveRecursive(m_disc);
    if (m_previousCache)
      CServiceBroker::RegisterDiscCache(m_previousCache);
    else
      CServiceBroker::UnregisterDiscCache();
  }

  //! The titles listed for a path of the disc
  std::vector<int> List(const std::string& path)
  {
    m_items.Clear();
    m_listed = CDirectory::GetDirectory(m_url + path, m_items, "", DIR_FLAG_BYPASS_CACHE);
    std::vector<int> titles;
    for (const auto& item : m_items)
    {
      if (const int title{URIUtils::GetDiscTitleFromPath(item->GetPath())}; title >= 0)
        titles.emplace_back(title);
    }
    return titles;
  }

  std::string m_disc;
  std::string m_url;
  CFileItemList m_items;
  bool m_listed{false};

private:
  std::shared_ptr<CDiscCache> m_previousCache;
};

using Titles = std::vector<int>;
} // namespace

TEST_F(TestDVDDirectory, TheMovieIsListedWithItsStreams)
{
  ASSERT_EQ(Titles({1}), List("root/main"));
  EXPECT_EQ(m_url + "title/01", m_items[0]->GetPath());

  const CVideoInfoTag& tag{*m_items[0]->GetVideoInfoTag()};
  EXPECT_EQ(6000U, tag.GetDuration());
  const CStreamDetails& streams{tag.m_streamDetails};
  EXPECT_EQ("mpeg2", streams.GetVideoCodec());
  EXPECT_EQ(576, streams.GetVideoHeight());
  EXPECT_EQ(6000, streams.GetVideoDuration());
  // Only those the title offers of the title set's
  ASSERT_EQ(1, streams.GetAudioStreamCount());
  EXPECT_EQ("ac3", streams.GetAudioCodec());
  EXPECT_EQ(6, streams.GetAudioChannels());
  EXPECT_EQ("en", streams.GetAudioLanguage().ToString());
  ASSERT_EQ(1, streams.GetSubtitleStreamCount());
  EXPECT_EQ("fr", streams.GetSubtitleLanguage().ToString());
}

// The second title is the first again, and the fourth is too short to be anything
TEST_F(TestDVDDirectory, TitlesThatAreNoneOfTheirOwnAreLeftOut)
{
  EXPECT_EQ(Titles({1, 3}), List("root/titles/all"));
  EXPECT_EQ(m_url + "menu", m_items[m_items.Size() - 1]->GetPath());
  EXPECT_EQ(Titles({3}), List("root/extras/titles"));
}

// The longer cut of a movie, the shorter one, and a documentary as long
TEST_F(TestDVDDirectory, OnlyACutOfTheMovieIsAVersionToStore)
{
  const uint32_t half{Time(0, 45, 0, 0)};
  const uint32_t scene{Time(0, 4, 0, 0)};
  const CellEntry first{.time = half, .vobId = 1, .cellId = 1};
  const CellEntry added{.time = scene, .vobId = 2, .cellId = 1};
  const CellEntry second{.time = half, .vobId = 1, .cellId = 2};
  const CellEntry otherFirst{.time = half, .vobId = 3, .cellId = 1};
  const CellEntry otherSecond{.time = half, .vobId = 3, .cellId = 2};
  WriteDisc(
      {{"VIDEO_TS.IFO", VideoManagerIfo(1, {{1, 1, 3}, {1, 2, 2}, {1, 3, 2}})},
       {"VTS_01_0.IFO", TitleSetIfo({{{1, 1}, {1, 2}, {1, 3}}, {{2, 1}, {2, 2}}, {{3, 1}, {3, 2}}},
                                    {EachCell(1, {first, added, second}, Time(1, 34, 0, 0)),
                                     EachCell(2, {first, second}, Time(1, 30, 0, 0)),
                                     EachCell(3, {otherFirst, otherSecond}, Time(1, 30, 0, 0))})}});

  EXPECT_EQ(Titles({1, 2}), List("root/main/all"));
  EXPECT_TRUE(m_listed);
  EXPECT_EQ(Titles({1}), List("root/main"));
  // Any is there for the user to choose
  EXPECT_EQ(Titles({1, 2, 3}), List("root/titles/all"));
}

TEST_F(TestDVDDirectory, ATitleIsListedByItsNumber)
{
  EXPECT_EQ(Titles({3}), List("title/03"));
  EXPECT_EQ(600U, m_items[0]->GetVideoInfoTag()->GetDuration());
  EXPECT_EQ(1, m_items[0]->GetVideoInfoTag()->m_streamDetails.GetAudioStreamCount());

  // One left out of the lists can still have been stored, or be named by an nfo
  EXPECT_EQ(Titles({2}), List("title/02"));

  EXPECT_EQ(Titles{}, List("title/05"));
  EXPECT_FALSE(m_listed);
  EXPECT_EQ(Titles{}, List("title/00"));
  EXPECT_FALSE(m_listed);
  EXPECT_EQ(Titles{}, List("menu"));
  EXPECT_FALSE(m_listed);
}

TEST_F(TestDVDDirectory, ATitleIsListedByItsNumberWhereTheDiscHasNoneToListOtherwise)
{
  WriteDisc({{"VIDEO_TS.IFO", VideoManagerIfo(1, {{1, 1}})},
             {"VTS_01_0.IFO", TitleSetIfo({{{1, 1}}}, {OneCell(1, 1, Time(0, 0, 0, 12))})}});

  EXPECT_EQ(Titles{}, List("root/titles/all"));
  EXPECT_EQ(Titles({1}), List("title/01"));
}

TEST_F(TestDVDDirectory, WhatWasReadIsKept)
{
  EXPECT_EQ(Titles({1}), List("root/main"));
  CDirectory::RemoveRecursive(URIUtils::AddFileToFolder(m_disc, "VIDEO_TS"));
  EXPECT_EQ(Titles({1, 3}), List("root/titles/all"));
}

TEST_F(TestDVDDirectory, ADiscThatCannotBeReadListsNothing)
{
  CDirectory::RemoveRecursive(URIUtils::AddFileToFolder(m_disc, "VIDEO_TS"));
  EXPECT_EQ(Titles{}, List("root/main"));
  EXPECT_FALSE(m_listed);
  EXPECT_EQ(Titles{}, List("title/01"));
  EXPECT_FALSE(m_listed);
}

// Its own menus may still play it, as they did before its titles were read
TEST_F(TestDVDDirectory, ADiscThatCannotBeReadIsPlayedThroughItsMenus)
{
  CDirectory::RemoveRecursive(URIUtils::AddFileToFolder(m_disc, "VIDEO_TS"));
  const std::string file{URIUtils::AddFileToFolder(m_disc, "VIDEO_TS", "VIDEO_TS.IFO")};
  CFileItemList items;
  CGUIComponent* const previousGUI{CServiceBroker::GetGUI()};
  CWinSystemBase* const previousWinSystem{CServiceBroker::GetWinSystem()};
  KODI::GUILIB::TEST::CTestWinSystem winSystem;
  CServiceBroker::RegisterWinSystem(&winSystem);
  {
    // Listing it may take long enough to look for the busy dialog, with the graphics lock
    KODI::GUILIB::TEST::CTestGUIComponent gui;
    EXPECT_TRUE(CDiscDirectoryHelper::GetOrShowPlaylistSelection(CFileItem{file, false}, items,
                                                                 MenuDecision::GET_MAIN_TITLE));
  }
  CServiceBroker::RegisterGUI(previousGUI);
  CServiceBroker::RegisterWinSystem(previousWinSystem);
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(file, items[0]->GetDynPath());

  // Nothing is stored for one while scanning
  items.Clear();
  EXPECT_FALSE(CDiscDirectoryHelper::GetOrShowPlaylistSelection(CFileItem{file, false}, items,
                                                                MenuDecision::SILENT));
  EXPECT_TRUE(items.IsEmpty());
}

// The path of an image doesn't tell its type, so what it was cached as is not taken for the other's
TEST_F(TestDVDDirectory, WhatWasReadAsABlurayIsNotTheDvds)
{
  PlaylistMap playlists;
  playlists[7].playlist = 7;
  CServiceBroker::GetDiscCache()->SetMaps(CURL{m_url}.GetHostName(),
                                          ::UTILS::DISCS::DiscType::BLURAY, playlists, {}, {});
  EXPECT_EQ(Titles({1}), List("root/main"));
}

TEST_F(TestDVDDirectory, TheDriveHasNothingToList)
{
  CFileItemList items;
  EXPECT_FALSE(CDirectory::GetDirectory("dvd://", items, "", DIR_FLAG_BYPASS_CACHE));
  EXPECT_FALSE(CDirectory::GetDirectory("dvd://1", items, "", DIR_FLAG_BYPASS_CACHE));
}

// The application plays nothing whose directory can't resolve it
TEST_F(TestDVDDirectory, ATitleIsPlayedByItsUrl)
{
  for (const char* path : {"title/01", "menu"})
  {
    CFileItem item{m_url + path, false};
    const std::unique_ptr<IDirectory> directory{CDirectoryFactory::Create(item)};
    ASSERT_NE(nullptr, directory);
    EXPECT_TRUE(directory->Resolve(item)) << path;
    EXPECT_EQ(m_url + path, item.GetDynPath());
  }
}

TEST_F(TestDVDDirectory, ATitleExistsWhereItsDiscDoesButIsNoFileToOpen)
{
  for (const char* path : {"title/01", "menu"})
  {
    EXPECT_TRUE(CFile::Exists(m_url + path)) << path;
    struct __stat64 disc = {};
    struct __stat64 title = {};
    ASSERT_EQ(0, CFile::Stat(URIUtils::GetDiscFile(m_url), &disc));
    ASSERT_EQ(0, CFile::Stat(m_url + path, &title)) << path;
    EXPECT_EQ(disc.st_size, title.st_size) << path;
    CFile file;
    EXPECT_FALSE(file.Open(m_url + path)) << path;
    EXPECT_FALSE(CFile::Delete(m_url + path)) << path;
  }
  EXPECT_FALSE(CFile::Exists(m_url + "root/main"));

  CDirectory::RemoveRecursive(URIUtils::AddFileToFolder(m_disc, "VIDEO_TS"));
  EXPECT_FALSE(CFile::Exists(m_url + "title/01"));
}
