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
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"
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
    if (Can(item, static_cast<Capability>(c), userCanWrite, Lookup::IN_BACKGROUND))
      result.insert(static_cast<Capability>(c));
  }
  return result;
}

CFileItem VideoItem(const std::string& path, TYPE type, int dbId, bool folder = false)
{
  CFileItem item{path, folder};
  item.GetVideoInfoTag()->SetMediaType(type);
  item.GetVideoInfoTag()->m_iDbId = dbId;
  // As the library lists a movie, by its default version
  if (type == TYPE::MOVIE && dbId > 0 && !KODI::VIDEO::IsVideoAssetFile(item))
    item.GetVideoInfoTag()->SetIsDefaultVideoVersion(true);
  return item;
}

CFileItem MusicItem(const std::string& path, TYPE type, int dbId, bool folder = false)
{
  CFileItem item{path, folder};
  item.GetMusicInfoTag()->SetDatabaseId(dbId, type);
  return item;
}

const std::set<Capability> PLAY_AND_RESUME{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED,
                                           C::CLEAR_POSITION, C::RESUME};
} // namespace

class TestItemCapabilities : public testing::Test
{
protected:
  void SetUp() override
  {
    for (const char* folder :
         {"videodb://movies/titles/", "videodb://tvshows/titles/1/",
          "videodb://tvshows/titles/1/1/", "videodb://musicvideos/titles/", "/movies/"})
      KODI::VIDEO::LIBRARY::RememberFolderScraper(folder, true);
    for (const char* folder :
         {"plugin://plugin.video.example/", "plugin://plugin.video.example/play/"})
      KODI::VIDEO::LIBRARY::RememberFolderScraper(folder, false);
  }

  void TearDown() override { KODI::VIDEO::LIBRARY::ForgetFolderScrapers(); }
};

TEST_F(TestItemCapabilities, LibraryMovie)
{
  const CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION,
                      C::RESUME, C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH,
                      C::REMOVE, C::MANAGE_SETS, C::VARIANTS, C::MANAGE_VARIANTS, C::MANAGE_EXTRAS,
                      C::LINK_TVSHOW}));
}

TEST_F(TestItemCapabilities, LibraryMovieWithExtras)
{
  CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetHasVideoExtras(true);
  EXPECT_TRUE(Can(item, C::EXTRAS, true));
}

TEST_F(TestItemCapabilities, LibraryMovieOpenedFromItsFile)
{
  const CFileItem item{VideoItem("/movies/a.mkv", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item),
            CapabilitiesOf(VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)));
}

TEST_F(TestItemCapabilities, LibraryMovieFromAPluginSource)
{
  CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  item.SetDynPath("plugin://plugin.video.example/play/1");
  EXPECT_EQ(CapabilitiesOf(item),
            CapabilitiesOf(VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)));
}

TEST_F(TestItemCapabilities, LibraryMovieOpenedByItsPluginFile)
{
  // As JSON-RPC builds it, or the video info dialog holds it after a refresh. The database keeps
  // the add-on's root as the folder of the file, while the source and its scraper are below it.
  CFileItem item{VideoItem("plugin://plugin.video.example/movies/5", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetFileNameAndPath("plugin://plugin.video.example/movies/5");
  item.GetVideoInfoTag()->m_strPath = "plugin://plugin.video.example/";
  KODI::VIDEO::LIBRARY::RememberFolderScraper("plugin://plugin.video.example/movies/", true);
  EXPECT_EQ(CapabilitiesOf(item),
            CapabilitiesOf(VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)));
}

TEST_F(TestItemCapabilities, LibraryMovieOpenedByItsStack)
{
  CFileItem item{VideoItem("stack:///stacked/a-cd1.mkv , /stacked/a-cd2.mkv", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetFileNameAndPath(item.GetPath());
  item.GetVideoInfoTag()->m_strPath = "/stacked/";
  KODI::VIDEO::LIBRARY::RememberFolderScraper("/stacked/", true);
  EXPECT_TRUE(CapabilitiesOf(item).contains(C::REFRESH));
}

TEST_F(TestItemCapabilities, LibraryTvShowOpenedByItsPluginPath)
{
  // As the video info dialog holds it after a refresh
  CFileItem item{VideoItem("plugin://plugin.video.example/show/1/", TYPE::TV_SHOW, 1, true)};
  item.GetVideoInfoTag()->m_strPath = "plugin://plugin.video.example/show/1/";
  EXPECT_TRUE(Can(item, C::PROGRESS, true));
  EXPECT_TRUE(Can(item, C::USER_RATING, true));
  EXPECT_TRUE(Can(item, C::CHOOSE_ART, true));
}

TEST_F(TestItemCapabilities, MovieListedAsAFolderOfItsVersionsAndExtras)
{
  // Played as it is listed, by the Play key
  CFileItem item{VideoItem("videodb://movies/titles/1/-2/", TYPE::MOVIE, 1, true)};
  item.SetProperty(KODI::ITEM::PROPERTY::IS_HYBRID_FOLDER, true);
  EXPECT_TRUE(Can(item, C::RESUME, true));
}

TEST_F(TestItemCapabilities, MovieVersionFile)
{
  const CFileItem item{VideoItem("videodb://movies/titles/1?videoversionid=2", TYPE::MOVIE, 1)};
  EXPECT_EQ(
      CapabilitiesOf(item),
      (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION, C::RESUME,
                C::USER_RATING, C::CHOOSE_ART, C::VARIANTS, C::MANAGE_VARIANTS, C::MANAGE_EXTRAS}));
}

TEST_F(TestItemCapabilities, MovieVersionListedByItsFile)
{
  // A version's file has the details of its movie
  CFileItem item{VideoItem("/movies/version.mkv", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetIsDefaultVideoVersion(false);
  EXPECT_FALSE(Can(item, C::REFRESH, true));
  item.GetVideoInfoTag()->SetIsDefaultVideoVersion(true);
  EXPECT_TRUE(Can(item, C::REFRESH, true, Lookup::IN_BACKGROUND));
}

TEST_F(TestItemCapabilities, AVersionOrAnExtraIsRemovedFromItsMovie)
{
  CFileItem version{VideoItem("videodb://movies/titles/1?videoversionid=2", TYPE::MOVIE, 1)};
  version.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::VERSION);
  EXPECT_TRUE(Can(version, C::REMOVE, true));

  // Removing the default version would remove the movie
  version.GetVideoInfoTag()->SetIsDefaultVideoVersion(true);
  EXPECT_FALSE(Can(version, C::REMOVE, true));

  CFileItem extra{VideoItem("videodb://movies/titles/1?assetType=2", TYPE::MOVIE, 1)};
  extra.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::EXTRA);
  EXPECT_TRUE(Can(extra, C::REMOVE, true));
  EXPECT_FALSE(Can(extra, C::REMOVE, false));
}

TEST_F(TestItemCapabilities, ExtraIsNotListedForItsExtras)
{
  CFileItem item{VideoItem("videodb://movies/titles/1?assetType=2", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetHasVideoExtras(true);
  item.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::EXTRA);
  EXPECT_FALSE(Can(item, C::EXTRAS, true));
}

TEST_F(TestItemCapabilities, MovieSet)
{
  const CFileItem item{VideoItem("videodb://movies/sets/1/", TYPE::VIDEO_COLLECTION, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION,
                      C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH, C::REMOVE, C::MANAGE_SETS}));
}

TEST_F(TestItemCapabilities, TvShow)
{
  const CFileItem item{VideoItem("videodb://tvshows/titles/1/", TYPE::TV_SHOW, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION,
                      C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH, C::REMOVE,
                      C::SCAN_NEW_CONTENT}));
}

TEST_F(TestItemCapabilities, Season)
{
  CFileItem item{VideoItem("videodb://tvshows/titles/1/1/", TYPE::SEASON, 1, true)};
  item.GetVideoInfoTag()->m_iSeason = 1;
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION,
                      C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH}));
}

TEST_F(TestItemCapabilities, SpecialsAndAllSeasonsKeepTheirTitle)
{
  CFileItem item{VideoItem("videodb://tvshows/titles/1/0/", TYPE::SEASON, 1, true)};
  item.GetVideoInfoTag()->m_iSeason = 0;
  EXPECT_FALSE(Can(item, C::EDIT_DETAILS, true));
  item.GetVideoInfoTag()->m_iSeason = -1;
  EXPECT_FALSE(Can(item, C::EDIT_DETAILS, true));
}

TEST_F(TestItemCapabilities, Episode)
{
  const CFileItem item{VideoItem("videodb://tvshows/titles/1/1/1", TYPE::EPISODE, 1)};
  EXPECT_EQ(
      CapabilitiesOf(item),
      (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION, C::RESUME,
                C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH, C::REMOVE}));
}

TEST_F(TestItemCapabilities, MusicVideo)
{
  const CFileItem item{VideoItem("videodb://musicvideos/titles/1", TYPE::MUSIC_VIDEO, 1)};
  EXPECT_EQ(
      CapabilitiesOf(item),
      (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION, C::RESUME,
                C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH, C::REMOVE}));
}

TEST_F(TestItemCapabilities, Tag)
{
  const CFileItem item{VideoItem("videodb://movies/tags/1/", TYPE::TAG, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED,
                                            C::CLEAR_POSITION, C::REMOVE, C::MANAGE_TAGS}));
}

TEST_F(TestItemCapabilities, Actor)
{
  const CFileItem item{VideoItem("videodb://movies/actors/1/", TYPE::ACTOR, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED,
                                            C::CLEAR_POSITION, C::CHOOSE_ART}));
}

TEST_F(TestItemCapabilities, Genre)
{
  const CFileItem item{VideoItem("videodb://movies/genres/1/", TYPE::GENRE, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION}));
}

TEST_F(TestItemCapabilities, RefreshNeedsAScraperForTheFolderExceptForSets)
{
  CFileItem movie{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  movie.GetVideoInfoTag()->m_strPath = "/unscraped/";
  KODI::VIDEO::LIBRARY::RememberFolderScraper("/unscraped/", false);
  EXPECT_FALSE(Can(movie, C::REFRESH, true, Lookup::IN_BACKGROUND));
  movie.GetVideoInfoTag()->m_strPath = "/movies/";
  EXPECT_TRUE(Can(movie, C::REFRESH, true, Lookup::IN_BACKGROUND));

  CFileItem set{VideoItem("videodb://movies/sets/1/", TYPE::VIDEO_COLLECTION, 1, true)};
  set.GetVideoInfoTag()->m_strPath = "/unscraped/";
  EXPECT_TRUE(Can(set, C::REFRESH, true));
}

TEST_F(TestItemCapabilities, RefreshAskedInTheBackgroundUsesWhatIsRemembered)
{
  CFileItem movie{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  EXPECT_TRUE(Can(movie, C::REFRESH, true, Lookup::IN_BACKGROUND));
  movie.GetVideoInfoTag()->m_strPath = "/unscraped/";
  KODI::VIDEO::LIBRARY::RememberFolderScraper("/unscraped/", false);
  EXPECT_FALSE(Can(movie, C::REFRESH, true, Lookup::IN_BACKGROUND));
}

TEST_F(TestItemCapabilities, RefreshOfAnItemOutsideTheLibraryAsksTheFolderItIsListedIn)
{
  CFileItem item{VideoItem("plugin://plugin.video.example/play/1", TYPE::EPISODE, -1)};
  item.GetVideoInfoTag()->m_strPath = "/movies/";
  EXPECT_FALSE(Can(item, C::REFRESH, true, Lookup::IN_BACKGROUND));
}

TEST_F(TestItemCapabilities, VideoFileOutsideTheLibrary)
{
  const CFileItem item{VideoItem("/movies/a.mkv", TYPE::NONE, -1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED,
                                            C::CLEAR_POSITION, C::RESUME, C::REFRESH}));
}

TEST_F(TestItemCapabilities, PluginVideo)
{
  const CFileItem item{VideoItem("plugin://plugin.video.example/1", TYPE::MOVIE, -1)};
  EXPECT_EQ(CapabilitiesOf(item), PLAY_AND_RESUME);
}

TEST_F(TestItemCapabilities, PluginVideoClaimingALibraryId)
{
  const CFileItem item{VideoItem("plugin://plugin.video.example/1", TYPE::MOVIE, 1)};
  EXPECT_EQ(CapabilitiesOf(item), PLAY_AND_RESUME);
}

TEST_F(TestItemCapabilities, PluginFolder)
{
  const CFileItem item{VideoItem("plugin://plugin.video.example/", TYPE::NONE, -1, true)};
  EXPECT_EQ(CapabilitiesOf(item), std::set<Capability>{});
}

TEST_F(TestItemCapabilities, ParentFolder)
{
  CFileItem item{VideoItem("videodb://movies/titles/", TYPE::NONE, -1, true)};
  item.SetLabel("..");
  EXPECT_TRUE(CapabilitiesOf(item).empty());
}

TEST_F(TestItemCapabilities, PlainFileWithoutTag)
{
  const CFileItem item{"/movies/a.mkv", false};
  EXPECT_EQ(CapabilitiesOf(item), PLAY_AND_RESUME);
}

TEST_F(TestItemCapabilities, LibrarySong)
{
  const CFileItem item{MusicItem("musicdb://songs/1.mp3", TYPE::SONG, 1)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED, C::CLEAR_POSITION,
                      C::RESUME, C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART}));
}

TEST_F(TestItemCapabilities, SongOutsideTheLibrary)
{
  const CFileItem item{MusicItem("/music/a.mp3", TYPE::NONE, -1)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::PROGRESS, C::MARK_FINISHED, C::MARK_UNFINISHED,
                                            C::CLEAR_POSITION, C::RESUME, C::USER_RATING}));
}

TEST_F(TestItemCapabilities, PluginSong)
{
  const CFileItem item{MusicItem("plugin://plugin.audio.example/1", TYPE::SONG, 1)};
  EXPECT_EQ(CapabilitiesOf(item), PLAY_AND_RESUME);
}

TEST_F(TestItemCapabilities, Album)
{
  const CFileItem item{MusicItem("musicdb://albums/1/", TYPE::ALBUM, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item),
            (std::set{C::USER_RATING, C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH}));
}

TEST_F(TestItemCapabilities, Artist)
{
  const CFileItem item{MusicItem("musicdb://artists/1/", TYPE::ARTIST, 1, true)};
  EXPECT_EQ(CapabilitiesOf(item), (std::set{C::EDIT_DETAILS, C::CHOOSE_ART, C::REFRESH}));
}

TEST_F(TestItemCapabilities, WhatKeepsNoProgress)
{
  for (const char* path : {"pvr://channels/tv/All channels/1.pvr", "/pictures/a.jpg",
                           "addons://user/xbmc.addon.video/plugin.video.example"})
    EXPECT_EQ(CapabilitiesOf(CFileItem{path, false}), std::set<Capability>{}) << path;
  EXPECT_FALSE(Can(MusicItem("musicdb://albums/1/", TYPE::ALBUM, 1, true), C::PROGRESS, true));
  EXPECT_FALSE(Can(MusicItem("musicdb://artists/1/", TYPE::ARTIST, 1, true), C::PROGRESS, true));
}

TEST_F(TestItemCapabilities, EveryCapabilityHasAName)
{
  std::set<Capability> named;
  for (const char* name :
       {"Progress", "MarkFinished", "MarkUnfinished", "Resume", "ClearPosition", "UserRating",
        "EditDetails", "ChooseArt", "Refresh", "Delete", "ManageSets", "ManageTags", "Variants",
        "ManageVariants", "Extras", "ManageExtras", "LinkTvShow", "ScanNewContent"})
  {
    const auto capability{CapabilityFromName(name)};
    ASSERT_TRUE(capability.has_value()) << name;
    named.insert(*capability);
  }
  for (int c{static_cast<int>(FIRST)}; c <= static_cast<int>(LAST); ++c)
    EXPECT_TRUE(named.contains(static_cast<Capability>(c))) << c;
}

TEST_F(TestItemCapabilities, NamesAreMatchedInAnyCase)
{
  EXPECT_EQ(CapabilityFromName("userrating"), C::USER_RATING);
  EXPECT_EQ(CapabilityFromName("USER_RATING"), std::nullopt);
  EXPECT_EQ(CapabilityFromName(""), std::nullopt);
}

TEST_F(TestItemCapabilities, ReadOnlyProfileOnlyLists)
{
  CFileItem item{VideoItem("videodb://movies/titles/1", TYPE::MOVIE, 1)};
  item.GetVideoInfoTag()->SetHasVideoExtras(true);
  EXPECT_EQ(CapabilitiesOf(item, false), (std::set{C::VARIANTS, C::EXTRAS}));
}

TEST_F(TestItemCapabilities, SubCapabilitiesNeedTheirMainCapability)
{
  // A plugin folder has no progress, so it can't be marked finished either
  const CFileItem item{"plugin://plugin.video.example/folder/", true};
  EXPECT_FALSE(Can(item, C::PROGRESS, true));
  EXPECT_FALSE(Can(item, C::MARK_FINISHED, true));
  EXPECT_FALSE(Can(item, C::MARK_UNFINISHED, true));
  EXPECT_FALSE(Can(item, C::CLEAR_POSITION, true));
  EXPECT_EQ(MainOf(C::MARK_UNFINISHED), C::PROGRESS);
  EXPECT_FALSE(MainOf(C::PROGRESS).has_value());
}

TEST_F(TestItemCapabilities, AnAddonItemCanDenyMarkingUnfinished)
{
  CFileItem item{VideoItem("plugin://plugin.video.example/play/1", TYPE::MOVIE, -1)};
  item.SetProperty("SupportsMarkUnwatched", false);
  EXPECT_TRUE(Can(item, C::MARK_FINISHED, true));
  EXPECT_FALSE(Can(item, C::MARK_UNFINISHED, true));
  EXPECT_TRUE(Can(item, C::CLEAR_POSITION, true));
}
