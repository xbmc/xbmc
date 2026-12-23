/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/VideoDatabaseDirectory/DirectoryNode.h"
#include "filesystem/VideoDatabaseDirectory/QueryParams.h"
#include "video/VideoDatabase.h"

#include <string>

#include <gtest/gtest.h>

using namespace XFILE::VIDEODATABASEDIRECTORY;

namespace
{
// Derived test class to expose protected member function to be tested
class CTestQueryParams : public CQueryParams
{
public:
  using CQueryParams::SetQueryParam;
};

struct NumericParamTestCase
{
  NodeType nodeType;
  std::string nodeName;
  long (CQueryParams::*getter)() const;
  long expectedValue;
  bool expectedValid;
};

const NumericParamTestCase g_NumericTestData[] = {
    // All numeric NodeTypes
    {NodeType::GENRE, "1", &CQueryParams::GetGenreId, 1, true},
    {NodeType::COUNTRY, "2", &CQueryParams::GetCountryId, 2, true},
    {NodeType::YEAR, "2020", &CQueryParams::GetYear, 2020, true},
    {NodeType::ACTOR, "3", &CQueryParams::GetActorId, 3, true},
    {NodeType::DIRECTOR, "4", &CQueryParams::GetDirectorId, 4, true},
    {NodeType::TITLE_MOVIES, "5", &CQueryParams::GetMovieId, 5, true},
    {NodeType::RECENTLY_ADDED_MOVIES, "6", &CQueryParams::GetMovieId, 6, true},
    {NodeType::TITLE_TVSHOWS, "7", &CQueryParams::GetTvShowId, 7, true},
    {NodeType::INPROGRESS_TVSHOWS, "8", &CQueryParams::GetTvShowId, 8, true},
    {NodeType::SEASONS, "9", &CQueryParams::GetSeason, 9, true},
    {NodeType::EPISODES, "10", &CQueryParams::GetEpisodeId, 10, true},
    {NodeType::RECENTLY_ADDED_EPISODES, "11", &CQueryParams::GetEpisodeId, 11, true},
    {NodeType::STUDIO, "12", &CQueryParams::GetStudioId, 12, true},
    {NodeType::TITLE_MUSICVIDEOS, "13", &CQueryParams::GetMVideoId, 13, true},
    {NodeType::RECENTLY_ADDED_MUSICVIDEOS, "14", &CQueryParams::GetMVideoId, 14, true},
    {NodeType::MUSICVIDEOS_ALBUM, "15", &CQueryParams::GetAlbumId, 15, true},
    {NodeType::SETS, "16", &CQueryParams::GetSetId, 16, true},
    {NodeType::TAGS, "17", &CQueryParams::GetTagId, 17, true},
    {NodeType::VIDEOVERSIONS, "18", &CQueryParams::GetVideoVersionId, 18, true},
    {NodeType::MOVIE_ASSET_TYPES, "19", &CQueryParams::GetVideoAssetType, 19, true},
    {NodeType::MOVIE_ASSETS, "20", &CQueryParams::GetVideoAssetId, 20, true},

    // Valid numeric values
    {NodeType::TITLE_MOVIES, "0", &CQueryParams::GetMovieId, 0, true},
    {NodeType::TITLE_MOVIES, "-1", &CQueryParams::GetMovieId, -1, true},
    {NodeType::TITLE_MOVIES, "-2", &CQueryParams::GetMovieId, -2, true},

    // Invalid numeric values
    {NodeType::TITLE_MOVIES, "123-folder.jpg", &CQueryParams::GetMovieId, 123, false},
    {NodeType::TITLE_MOVIES, "123abc", &CQueryParams::GetMovieId, 123, false},
    {NodeType::TITLE_MOVIES, "folder.jpg", &CQueryParams::GetMovieId, 0, false},
    {NodeType::TITLE_MOVIES, "", &CQueryParams::GetMovieId, 0, false},
    {NodeType::TITLE_MOVIES, " 123", &CQueryParams::GetMovieId, 0, false},
    {NodeType::TITLE_MOVIES, "+123", &CQueryParams::GetMovieId, 0, false},
    {NodeType::TITLE_MOVIES, "99999999999999999999999999", &CQueryParams::GetMovieId, 0, false},
};

class TestQueryParamsNumeric : public ::testing::TestWithParam<NumericParamTestCase>
{
};

TEST_P(TestQueryParamsNumeric, SetQueryParam)
{
  const auto& param = GetParam();
  CTestQueryParams params;
  params.SetQueryParam(param.nodeType, param.nodeName);
  EXPECT_EQ((params.*param.getter)(), param.expectedValue) << "nodeName: " << param.nodeName;
  EXPECT_EQ(params.IsValid(), param.expectedValid) << "nodeName: " << param.nodeName;
}

INSTANTIATE_TEST_SUITE_P(TestQueryParams,
                         TestQueryParamsNumeric,
                         ::testing::ValuesIn(g_NumericTestData));

struct ContentParamTestCase
{
  NodeType nodeType;
  std::string nodeName;
  VideoDbContentType expectedContentType;
};

const ContentParamTestCase g_ContentTestData[] = {
    // nodes that set the content
    {NodeType::OVERVIEW, "tvshows", VideoDbContentType::TVSHOWS},
    {NodeType::OVERVIEW, "musicvideos", VideoDbContentType::MUSICVIDEOS},
    {NodeType::OVERVIEW, "movies", VideoDbContentType::MOVIES},
    {NodeType::OVERVIEW, "anything", VideoDbContentType::MOVIES},

    // some nodes that do not set the content
    {NodeType::ROOT, "", VideoDbContentType::UNKNOWN},
    {NodeType::MOVIES_OVERVIEW, "titles", VideoDbContentType::UNKNOWN},
    {NodeType::RECENTLY_ADDED_MOVIES, "6", VideoDbContentType::UNKNOWN},
    {NodeType::NONE, "anything", VideoDbContentType::UNKNOWN},
};

class TestQueryParamsContent : public ::testing::TestWithParam<ContentParamTestCase>
{
};

TEST_P(TestQueryParamsContent, SetQueryParam)
{
  const auto& param = GetParam();
  CTestQueryParams params;
  params.SetQueryParam(param.nodeType, param.nodeName);
  EXPECT_EQ(params.GetContentType(), static_cast<long>(param.expectedContentType))
      << "nodeName: " << param.nodeName;
}

INSTANTIATE_TEST_SUITE_P(TestQueryParams,
                         TestQueryParamsContent,
                         ::testing::ValuesIn(g_ContentTestData));

TEST(TestQueryParams, Defaults)
{
  CTestQueryParams params;
  EXPECT_TRUE(params.IsValid());
  EXPECT_EQ(params.GetContentType(), static_cast<long>(VideoDbContentType::UNKNOWN));
  EXPECT_EQ(params.GetMovieId(), -1);
  EXPECT_EQ(params.GetYear(), -1);
  EXPECT_EQ(params.GetGenreId(), -1);
  EXPECT_EQ(params.GetCountryId(), -1);
  EXPECT_EQ(params.GetActorId(), -1);
  EXPECT_EQ(params.GetAlbumId(), -1);
  EXPECT_EQ(params.GetDirectorId(), -1);
  EXPECT_EQ(params.GetTvShowId(), -1);
  EXPECT_EQ(params.GetSeason(), -1);
  EXPECT_EQ(params.GetEpisodeId(), -1);
  EXPECT_EQ(params.GetStudioId(), -1);
  EXPECT_EQ(params.GetMVideoId(), -1);
  EXPECT_EQ(params.GetSetId(), -1);
  EXPECT_EQ(params.GetTagId(), -1);
  EXPECT_EQ(params.GetVideoVersionId(), -1);
  EXPECT_EQ(params.GetVideoAssetType(), -1);
  EXPECT_EQ(params.GetVideoAssetId(), -1);
}

TEST(TestQueryParams, InvalidRemainsInvalidAfterValidSet)
{
  CTestQueryParams params;
  params.SetQueryParam(NodeType::TITLE_MOVIES, "123-folder.jpg");
  EXPECT_FALSE(params.IsValid());

  params.SetQueryParam(NodeType::MOVIE_ASSETS, "42");
  EXPECT_EQ(params.GetVideoAssetId(), 42);
  EXPECT_FALSE(params.IsValid());
}
} // namespace
