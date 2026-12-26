/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamBluray.h"
#include "media/MediaType.h"
#include "utils/Variant.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"

#include <chrono>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
constexpr const char* DISC_PATH{"/movies/Film/BDMV/index.bdmv"};

// A Blu-ray playing a playlist without its menu
class TestPlaylistStream : public CDVDInputStreamBluray
{
public:
  TestPlaylistStream() : CDVDInputStreamBluray(nullptr, CFileItem{DISC_PATH, false})
  {
    m_titleInfo = &m_playlistInfo;
  }

  // Not libbluray's to free
  ~TestPlaylistStream() override { m_titleInfo = nullptr; }

  // As BD_EVENT_PLAYLIST does, which needs a disc to read the playlist from
  void ChangePlaylist(uint32_t playlist, std::chrono::seconds duration)
  {
    m_playlistInfo.playlist = playlist;
    m_playlistInfo.duration = static_cast<uint64_t>(duration.count()) * 90000;
  }

  // What closing an item that played for this long makes of it
  UpdateState Close(CFileItem& item, std::chrono::milliseconds time, bool stopped = true)
  {
    item.GetVideoInfoTag();
    bool closed{stopped};
    return UpdateItemFromSavedStates(item, static_cast<double>(time.count()), closed);
  }

private:
  BLURAY_TITLE_INFO m_playlistInfo{};
};
} // namespace

// The five minutes tell the main title from the clips a menu plays, of which there are none here
TEST(TestDVDInputStreamBluray, AShortPlaylistThatIsTheItemIsWhatPlayed)
{
  using enum CDVDInputStream::UpdateState;
  for (const std::string& path :
       {std::string{"bluray://%2fmovies%2fFilm%2f/BDMV/PLAYLIST/00024.mpls"},
        std::string{"/movies/Film/BDMV/PLAYLIST/00024.mpls"}})
  {
    SCOPED_TRACE(path);
    TestPlaylistStream stream;
    stream.ChangePlaylist(24, 2min);

    CFileItem stopped{path, false};
    EXPECT_EQ(NONE, stream.Close(stopped, 1min));
    EXPECT_TRUE(stopped.GetProperty("stopped_before_end").asBoolean(false));
    EXPECT_EQ(path, stopped.GetDynPath());

    CFileItem finished{path, false};
    EXPECT_EQ(FINISHED, stream.Close(finished, 2min));
  }
}

// Such as one that fails to open, or is stopped while it opens
TEST(TestDVDInputStreamBluray, APlaylistThatNeverStartedIsNotPlayed)
{
  for (const std::chrono::minutes duration : {2min, 45min})
  {
    SCOPED_TRACE(duration.count());
    TestPlaylistStream stream;
    stream.ChangePlaylist(24, duration);

    CFileItem item{"bluray://%2fmovies%2fFilm%2f/BDMV/PLAYLIST/00024.mpls", false};
    EXPECT_EQ(CDVDInputStream::UpdateState::NOT_PLAYED, stream.Close(item, 0ms));
    EXPECT_FALSE(item.GetProperty("no_main_title").asBoolean(false));
  }
}

// The last five seconds count as the end, but are much of a playlist this short
TEST(TestDVDInputStreamBluray, AVeryShortPlaylistIsNotFinishedByAStopWellBeforeItsEnd)
{
  using enum CDVDInputStream::UpdateState;
  const std::string path{"bluray://%2fmovies%2fFilm%2f/BDMV/PLAYLIST/00024.mpls"};
  TestPlaylistStream stream;
  stream.ChangePlaylist(24, 12s);

  CFileItem item{path, false};
  EXPECT_EQ(NONE, stream.Close(item, 7500ms));
  EXPECT_EQ(FINISHED, stream.Close(item, 11s));
  // Its time can be some way off when it ends by itself
  EXPECT_EQ(FINISHED, stream.Close(item, 7500ms, false));
}

// The trailer picked is saved as the movie's file, so that the movie plays it from then on
TEST(TestDVDInputStreamBluray, AShortPlaylistOfALibraryMovieIsNotItsMainTitle)
{
  const std::string path{"bluray://%2fmovies%2fFilm%2f/BDMV/PLAYLIST/00024.mpls"};
  TestPlaylistStream stream;
  stream.ChangePlaylist(24, 2min);

  CFileItem movie{path, false};
  movie.GetVideoInfoTag()->m_type = MediaTypeMovie;
  EXPECT_EQ(CDVDInputStream::UpdateState::NOT_PLAYED, stream.Close(movie, 2min));

  CFileItem episode{path, false};
  episode.GetVideoInfoTag()->m_type = MediaTypeEpisode;
  EXPECT_EQ(CDVDInputStream::UpdateState::FINISHED, stream.Close(episode, 2min));
}

// The library lists it with the media type of its movie
TEST(TestDVDInputStreamBluray, AShortPlaylistOfALibraryMoviesExtraIsWhatPlayed)
{
  TestPlaylistStream stream;
  stream.ChangePlaylist(24, 2min);

  CFileItem extra{"bluray://%2fmovies%2fFilm%2f/BDMV/PLAYLIST/00024.mpls", false};
  extra.GetVideoInfoTag()->m_type = MediaTypeMovie;
  extra.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::EXTRA);
  EXPECT_EQ(CDVDInputStream::UpdateState::FINISHED, stream.Close(extra, 2min));
}

// A trailer picked from a movie's disc doesn't make the movie watched
TEST(TestDVDInputStreamBluray, AShortPlaylistPickedForAnItemIsNotItsMainTitle)
{
  const std::string path{"bluray://%2fmovies%2fFilm%2f/BDMV/PLAYLIST/00024.mpls"};
  TestPlaylistStream stream;
  stream.ChangePlaylist(24, 2min);

  CFileItem item{DISC_PATH, false};
  item.SetDynPath(path);
  item.SetProperty("unresolved_path", DISC_PATH);
  EXPECT_EQ(CDVDInputStream::UpdateState::NOT_PLAYED, stream.Close(item, 2min));

  // Unless it is the one the item has already
  item.SetDynPath(path);
  item.SetProperty("unresolved_path", path);
  EXPECT_EQ(CDVDInputStream::UpdateState::FINISHED, stream.Close(item, 2min));

  // Nor is a library item picked, though the url it is listed by is kept
  CFileItem episode{path, false};
  episode.SetProperty("original_listitem_url", "videodb://tvshows/titles/1/1/1");
  EXPECT_EQ(CDVDInputStream::UpdateState::FINISHED, stream.Close(episode, 2min));
}
