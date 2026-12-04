/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "media/ItemCapabilities.h"
#include "media/MediaType.h"
#include "music/tags/MusicInfoTag.h"
#include "utils/ItemProperties.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"

#include <set>
#include <string>

#include <gtest/gtest.h>

using namespace KODI::MEDIA;
using C = Capability;

namespace
{
constexpr Capability FIRST{C::PROGRESS};
constexpr Capability LAST{C::SCAN_NEW_CONTENT};

std::set<Capability> CapabilitiesOf(const CFileItem& item, bool userCanWrite = true)
{
  std::set<Capability> result;
  for (int c{static_cast<int>(FIRST)}; c <= static_cast<int>(LAST); ++c)
  {
    if (Can(item, static_cast<Capability>(c), userCanWrite))
      result.insert(static_cast<Capability>(c));
  }
  return result;
}

CFileItem VideoItem(const std::string& path, TYPE type, int dbId, bool folder = false)
{
  CFileItem item{path, folder};
  item.GetVideoInfoTag()->SetMediaType(type);
  item.GetVideoInfoTag()->m_iDbId = dbId;
  return item;
}

CFileItem MusicItem(const std::string& path, TYPE type, int dbId, bool folder = false)
{
  CFileItem item{path, folder};
  item.GetMusicInfoTag()->SetDatabaseId(dbId, type);
  return item;
}

const std::set<Capability> PLAY_AND_RESUME{C::PROGRESS, C::RESUME};
} // namespace

TEST(TestItemCapabilities, LibraryMovie)
{
  const CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::RESUME, C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART,
                      C::REFRESH, C::REMOVE, C::MANAGE_SETS, C::VARIANTS, C::MANAGE_VARIANTS,
                      C::MANAGE_EXTRAS, C::LINK_TVSHOW}));
}

TEST(TestItemCapabilities, LibraryMovieWithExtras)
{
  CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetHasVideoExtras(true);
  EXPECT_TRUE(Can(item, C::EXTRAS, true));
}

TEST(TestItemCapabilities, LibraryMovieOpenedFromItsFile)
{
  const CFileItem item{VideoItem("/movies/a.mkv", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item),
            CapabilitiesOf(VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)));
}

TEST(TestItemCapabilities, LibraryMovieFromAPluginSource)
{
  CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  item.SetDynPath("plugin://plugin.video.example/play/1");
  EXPECT_EQ(CapabilitiesOf(item),
            CapabilitiesOf(VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)));
}

TEST(TestItemCapabilities, LibraryMovieOpenedByItsPluginFile)
{
  // As the video info dialog holds it after a refresh
  CFileItem item{VideoItem("plugin://plugin.video.example/?movie=1", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetFileNameAndPath("plugin://plugin.video.example/?movie=1");
  EXPECT_EQ(CapabilitiesOf(item),
            CapabilitiesOf(VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)));
}

TEST(TestItemCapabilities, LibraryTvShowOpenedByItsPluginPath)
{
  // As the video info dialog holds it after a refresh
  CFileItem item{VideoItem("plugin://plugin.video.example/show/1/", TYPE::TV_SHOW, 1, true)};
  item.GetVideoInfoTag()->m_strPath = "plugin://plugin.video.example/show/1/";
  EXPECT_TRUE(Can(item, C::PROGRESS, true));
  EXPECT_TRUE(Can(item, C::USER_RATING, true));
  EXPECT_TRUE(Can(item, C::CHOOSE_ART, true));
}

TEST(TestItemCapabilities, MovieListedAsAFolderOfItsVersionsAndExtras)
{
  // Played as it is listed, by the Play key
  CFileItem item{VideoItem("videodb://movies/titles/1/-2/", TYPE::MOVIE, 1, true)};
  item.SetProperty(KODI::ITEM::PROPERTY::IS_HYBRID_FOLDER, true);
  EXPECT_TRUE(Can(item, C::RESUME, true));
}

TEST(TestItemCapabilities, MovieVersionFile)
{
  const CFileItem item{VideoItem("videodb://movies/titles/1?videoversionid=2", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::USER_RATING, C::CHOOSE_ART,
                                            C::VARIANTS, C::MANAGE_VARIANTS, C::MANAGE_EXTRAS}));
}

TEST(TestItemCapabilities, ExtraIsNotListedForItsExtras)
{
  CFileItem item{VideoItem("videodb://movies/titles/1?assetType=2", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetHasVideoExtras(true);
  item.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::EXTRA);
  EXPECT_FALSE(Can(item, C::EXTRAS, true));
}

TEST(TestItemCapabilities, MovieSet)
{
  const CFileItem item{VideoItem("videodb://movies/sets/1/", TYPE::VIDEO_COLLECTION, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH,
                                            C::REMOVE, C::MANAGE_SETS}));
}

TEST(TestItemCapabilities, TvShow)
{
  const CFileItem item{VideoItem("videodb://tvshows/titles/1/", TYPE::TV_SHOW, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH,
                      C::REMOVE, C::SCAN_NEW_CONTENT}));
}

TEST(TestItemCapabilities, Season)
{
  CFileItem item{VideoItem("videodb://tvshows/titles/1/1/", TYPE::SEASON, 1, true)};
  item.GetVideoInfoTag()->m_iSeason = 1;
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH}));
}

TEST(TestItemCapabilities, SpecialsAndAllSeasonsKeepTheirTitle)
{
  CFileItem item{VideoItem("videodb://tvshows/titles/1/0/", TYPE::SEASON, 1, true)};
  item.GetVideoInfoTag()->m_iSeason = 0;
  EXPECT_FALSE(Can(item, C::EDIT_DETAILS, true));
  item.GetVideoInfoTag()->m_iSeason = -1;
  EXPECT_FALSE(Can(item, C::EDIT_DETAILS, true));
}

TEST(TestItemCapabilities, Episode)
{
  const CFileItem item{VideoItem("videodb://tvshows/titles/1/1/1", TYPE::EPISODE, 1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::USER_RATING, C::EDIT_DETAILS,
                                            C::CHOOSE_ART, C::REFRESH, C::REMOVE}));
}

TEST(TestItemCapabilities, MusicVideo)
{
  const CFileItem item{VideoItem("videodb://musicvideos/titles/1", TYPE::MUSIC_VIDEO, 1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::USER_RATING, C::EDIT_DETAILS,
                                            C::CHOOSE_ART, C::REFRESH, C::REMOVE}));
}

TEST(TestItemCapabilities, Tag)
{
  const CFileItem item{VideoItem("videodb://movies/tags/1/", TYPE::TAG, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::REMOVE, C::MANAGE_TAGS}));
}

TEST(TestItemCapabilities, Actor)
{
  const CFileItem item{VideoItem("videodb://movies/actors/1/", TYPE::ACTOR, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::CHOOSE_ART}));
}

TEST(TestItemCapabilities, Genre)
{
  const CFileItem item{VideoItem("videodb://movies/genres/1/", TYPE::GENRE, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS}));
}

TEST(TestItemCapabilities, VideoFileOutsideTheLibrary)
{
  const CFileItem item{VideoItem("/movies/a.mkv", TYPE::NONE, -1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::REFRESH}));
}

TEST(TestItemCapabilities, PluginVideo)
{
  const CFileItem item{VideoItem("plugin://plugin.video.example/1", TYPE::MOVIE, -1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::REFRESH}));
}

TEST(TestItemCapabilities, PluginVideoClaimingALibraryId)
{
  const CFileItem item{VideoItem("plugin://plugin.video.example/1", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::REFRESH}));
}

TEST(TestItemCapabilities, PluginFolder)
{
  const CFileItem item{VideoItem("plugin://plugin.video.example/", TYPE::NONE, -1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::REFRESH}));
}

TEST(TestItemCapabilities, ParentFolder)
{
  CFileItem item{VideoItem("videodb://movies/titles/", TYPE::NONE, -1, true)};
  item.SetLabel("..");
  EXPECT_TRUE(CapabilitiesOf(item).empty());
}

TEST(TestItemCapabilities, PlainFileWithoutTag)
{
  const CFileItem item{"/movies/a.mkv", false};
  EXPECT_EQ(CapabilitiesOf(item), PLAY_AND_RESUME);
}

TEST(TestItemCapabilities, LibrarySong)
{
  const CFileItem item{MusicItem("musicdb://songs/1.mp3", TYPE::SONG, 1)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::RESUME, C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART}));
}

TEST(TestItemCapabilities, SongOutsideTheLibrary)
{
  const CFileItem item{MusicItem("/music/a.mp3", TYPE::NONE, -1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::RESUME, C::USER_RATING}));
}

TEST(TestItemCapabilities, PluginSong)
{
  const CFileItem item{MusicItem("plugin://plugin.audio.example/1", TYPE::SONG, 1)};
  EXPECT_EQ(CapabilitiesOf(item), PLAY_AND_RESUME);
}

TEST(TestItemCapabilities, Album)
{
  const CFileItem item{MusicItem("musicdb://albums/1/", TYPE::ALBUM, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH}));
}

TEST(TestItemCapabilities, Artist)
{
  const CFileItem item{MusicItem("musicdb://artists/1/", TYPE::ARTIST, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH}));
}

TEST(TestItemCapabilities, WhatKeepsNoProgress)
{
  for (const char* path : {"pvr://channels/tv/All channels/1.pvr", "/pictures/a.jpg",
                           "addons://user/xbmc.addon.video/plugin.video.example"})
    EXPECT_EQ(CapabilitiesOf(CFileItem{path, false}), std::set<Capability>{}) << path;
  EXPECT_FALSE(Can(MusicItem("musicdb://albums/1/", TYPE::ALBUM, 1, true), C::PROGRESS, true));
  EXPECT_FALSE(Can(MusicItem("musicdb://artists/1/", TYPE::ARTIST, 1, true), C::PROGRESS, true));
}

TEST(TestItemCapabilities, ReadOnlyProfileOnlyLists)
{
  CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetHasVideoExtras(true);
  EXPECT_EQ(CapabilitiesOf(item, false), (std::set{C::VARIANTS, C::EXTRAS}));
}
