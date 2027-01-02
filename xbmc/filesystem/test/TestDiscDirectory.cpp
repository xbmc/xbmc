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
#include "URL.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "filesystem/DiscCache.h"
#include "filesystem/DiscDirectory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "language/LanguageTag.h"
#include "utils/DiscsUtils.h"
#include "utils/URIUtils.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;
using KODI::LANGUAGE::CLanguageTag;
using ::UTILS::DISCS::DiscType;

class TestDiscDirectory : public ::testing::Test
{
protected:
  static bool FilterPlaylists(std::vector<PlaylistInformation>& playlists)
  {
    return CDiscDirectory::FilterPlaylists(playlists);
  }

  static void ProcessPlaylist(PlaylistMap& playlists,
                              PlaylistInformation& titleInfo,
                              ClipMap& clips)
  {
    CDiscDirectory::ProcessPlaylist(playlists, titleInfo, clips);
  }
};

namespace
{
PlaylistInformation MakePlaylist(unsigned int playlist,
                                 std::chrono::milliseconds duration,
                                 std::vector<unsigned int> clips,
                                 std::vector<std::chrono::milliseconds> chapters = {1min})
{
  PlaylistInformation info;
  info.playlist = playlist;
  info.duration = duration;
  info.clips = std::move(clips);
  info.chapters = std::move(chapters);
  return info;
}

std::vector<unsigned int> PlaylistNumbers(const std::vector<PlaylistInformation>& playlists)
{
  std::vector<unsigned int> numbers;
  numbers.reserve(playlists.size());
  for (const PlaylistInformation& playlist : playlists)
    numbers.emplace_back(playlist.playlist);
  return numbers;
}
} // namespace

//
// ---- FilterPlaylists -------------------------------------------------------
//

// No playlists at all
TEST_F(TestDiscDirectory, FilterPlaylists_NoPlaylists)
{
  std::vector<PlaylistInformation> playlists;

  EXPECT_FALSE(FilterPlaylists(playlists));
  EXPECT_TRUE(playlists.empty());
}

// No valid playlists
TEST_F(TestDiscDirectory, FilterPlaylists_EveryPlaylistDiscarded)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 0ms, {}), // No clips
      MakePlaylist(801u, 500ms, {1u}), // Under a second
      MakePlaylist(802u, 2h, {1u, 1u}), // Repeated clip
  };

  EXPECT_FALSE(FilterPlaylists(playlists));
  EXPECT_TRUE(playlists.empty());
}

// A single playlist means the duplicate comparison has no pair to consider
TEST_F(TestDiscDirectory, FilterPlaylists_SinglePlaylistIsKept)
{
  std::vector<PlaylistInformation> playlists{MakePlaylist(800u, 2h, {1u})};

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});
}

TEST_F(TestDiscDirectory, FilterPlaylists_RemovesPlaylistsWithoutClips)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {}),
      MakePlaylist(801u, 2h, {1u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

TEST_F(TestDiscDirectory, FilterPlaylists_RemovesPlaylistsShorterThanASecond)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 999ms, {1u}),
      MakePlaylist(801u, 1s, {2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A playlist playing nothing but the same clip over and over is a loop (eg. a menu background)
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesLoopingPlaylists)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 1u, 1u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});

  // A reel assembled from a few clips played over and over is a loop too
  // (Example: Fast X, where playlist 149 plays 3 clips 251 times)
  std::vector<unsigned int> reel;
  for (int i = 0; i < 30; i++)
    reel.insert(reel.end(), {1u, 2u, 3u});

  playlists = {
      MakePlaylist(800u, 2h, reel),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A movie can revisit a clip, so a playlist that isn't looping over its clips is kept.
// (Example: Blackhat, where the feature is clips 0,4,4 and the disc holds nothing else)
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsRevisitingAClip)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {0u, 4u, 4u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// Duplicates are matched on clips, chapters, audio and subtitle streams.
// The lowest numbered playlist is the one kept, whatever order the disc lists them in.
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesDuplicatesKeepingTheLowestNumbered)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 2u}),
      MakePlaylist(801u, 2h, {1u, 2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});

  playlists = {
      MakePlaylist(801u, 2h, {1u, 2u}),
      MakePlaylist(799u, 2h, {1u, 2u}),
      MakePlaylist(800u, 2h, {1u, 2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{799u});
}

// Differing in any compared field is enough to be a distinct title
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByClips)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 2u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByChapters)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}, {1min}),
      MakePlaylist(801u, 2h, {1u}, {1min, 2min}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// Playlists can play the same clips from the same chapter starts but to different out times,
// making them distinct cuts rather than copies
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByDuration)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}, {1min, 2min}),
      MakePlaylist(801u, 2h + 3min, {1u}, {1min, 2min}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// Streams alike in language and coding are distinct all the same (eg. a commentary and the main
// mix), so playlists presenting different ones are distinct titles
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByPresentedStreams)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[0].presentedStreams = {0x1100};
  playlists[1].presentedStreams = {0x1101};

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// A picture-in-picture copy is the one removed, even when numbered first
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesAPictureInPictureCopyKeepingThePlainOne)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[0].hasSecondaryVideo = true;

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A copy with a Dolby Vision enhancement layer is the one kept, even when numbered second
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesDuplicatesKeepingTheDolbyVisionOne)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[1].hasDolbyVision = true;

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// Being picture-in-picture outweighs carrying Dolby Vision, as such a copy never leads
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesAPictureInPictureCopyEvenWithDolbyVision)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[1].hasSecondaryVideo = true;
  playlists[1].hasDolbyVision = true;

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});
}

// Three copies must all collapse to one, not just the adjacent pair
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesAllCopiesOfADuplicate)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
      MakePlaylist(802u, 2h, {1u}),
      MakePlaylist(803u, 2h, {2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 803u}));
}

// What a playlist offers has to survive being recorded, or the movie and episode searches decide
// on a playlist described differently to the one the disc holds
TEST_F(TestDiscDirectory, ProcessPlaylist_CarriesThePlaylistThrough)
{
  PlaylistInformation titleInfo{MakePlaylist(801u, 2h, {1u, 2u}, {1min, 2min})};
  titleInfo.clipDuration = {{1u, 1h}, {2u, 1h}};
  titleInfo.hasSecondaryVideo = true;

  AudioStreamInfo audio;
  audio.language = CLanguageTag::Parse("eng");
  titleInfo.audioStreams.emplace_back(audio);

  SubtitleStreamInfo subtitle;
  subtitle.language = CLanguageTag::Parse("fra");
  titleInfo.pgStreams.emplace_back(subtitle);

  PlaylistMap playlists;
  ClipMap clips;
  ProcessPlaylist(playlists, titleInfo, clips);

  ASSERT_TRUE(playlists.contains(801u));
  const PlaylistInformation& recorded{playlists[801u]};
  EXPECT_EQ(recorded.playlist, 801u);
  EXPECT_EQ(recorded.duration, 2h);
  EXPECT_EQ(recorded.clips, (std::vector<unsigned int>{1u, 2u}));
  EXPECT_EQ(recorded.chapters.size(), titleInfo.chapters.size());
  EXPECT_EQ(recorded.audioStreams.size(), 1U);
  EXPECT_EQ(recorded.pgStreams.size(), 1U);
  EXPECT_EQ(recorded.languages, "en");
  EXPECT_TRUE(recorded.hasSecondaryVideo);

  // The clips are recorded once, in the clip map, along with which playlists reference them
  EXPECT_TRUE(recorded.clipDuration.empty());
  ASSERT_TRUE(clips.contains(1u));
  EXPECT_EQ(clips[1u].duration, 1h);
  EXPECT_EQ(clips[1u].playlists, (std::vector<unsigned int>{801u}));
}

//
// ---- GetDirectory ----------------------------------------------------------
//

namespace
{
using Numbers = std::vector<unsigned int>;

//! A disc holding the playlists it is given
class CTestDisc : public CDiscDirectory
{
public:
  explicit CTestDisc(std::vector<PlaylistInformation> playlists, DiscType type = DiscType::BLURAY)
    : m_playlists(std::move(playlists)),
      m_type(type)
  {
  }

  bool m_menuSupport{false};
  Numbers m_titlePlaylists;

  //! How often the disc has been read
  int m_reads{0};
  //! The path listed that is not below root/
  std::string m_listed;

private:
  DiscType GetDiscType() const override { return m_type; }
  bool ReadPlaylists(std::vector<PlaylistInformation>& playlists) override
  {
    ++m_reads;
    playlists = m_playlists;
    return !playlists.empty();
  }
  void SetPlaylistStreamDetails(const PlaylistInformation& playlist, CFileItem& item) override {}
  bool HasMenuSupport() override { return m_menuSupport; }
  Numbers GetTitlePlaylists(const PlaylistMap& playlists) override { return m_titlePlaylists; }
  bool ListPath(CFileItemList& items) override
  {
    m_listed = m_url.GetFileName();
    return true;
  }

  std::vector<PlaylistInformation> m_playlists;
  DiscType m_type;
};

class TestDiscDirectoryListing : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_previousCache = CServiceBroker::GetDiscCache();
    m_cache = std::make_shared<CDiscCache>();
    CServiceBroker::RegisterDiscCache(m_cache);
  }

  void TearDown() override
  {
    if (m_previousCache)
      CServiceBroker::RegisterDiscCache(m_previousCache);
    else
      CServiceBroker::UnregisterDiscCache();
  }

  std::shared_ptr<CDiscCache> m_cache;

private:
  std::shared_ptr<CDiscCache> m_previousCache;
};

//! The numbers of the playlists listed, without the options to list all titles or show the menu
Numbers Listed(const CFileItemList& items)
{
  Numbers numbers;
  for (const auto& item : items)
  {
    if (const int number{URIUtils::GetDiscTitleFromPath(item->GetPath())}; number >= 0)
      numbers.emplace_back(static_cast<unsigned int>(number));
  }
  return numbers;
}

Numbers List(CDiscDirectory& disc, const std::string& path)
{
  CFileItemList items;
  disc.GetDirectory(CURL{path}, items);
  return Listed(items);
}

bool HasPath(const CFileItemList& items, const std::string& path)
{
  return std::ranges::any_of(items, [&path](const auto& item) { return item->GetPath() == path; });
}

const std::string MOVIE{"bluray://%2fsomepath%2fMovie%2f/"};
const std::string EPISODES{"bluray://%2fsomepath%2fShow%2fS01E01E02%2f/"};

//! A movie, a longer cut of it, and an extra
std::vector<PlaylistInformation> MoviePlaylists()
{
  std::vector<PlaylistInformation> playlists{MakePlaylist(1u, 110min, {1u}, {0min, 50min}),
                                             MakePlaylist(2u, 120min, {2u}, {0min, 60min}),
                                             MakePlaylist(3u, 20min, {3u}, {0min})};
  for (PlaylistInformation& playlist : playlists)
    playlist.audioStreams.emplace_back().language = CLanguageTag::Parse("eng");
  return playlists;
}

std::vector<PlaylistInformation> EpisodePlaylists()
{
  return {MakePlaylist(1u, 45min, {1u}, {0min, 20min}),
          MakePlaylist(2u, 46min, {2u}, {0min, 20min}), MakePlaylist(3u, 2min, {3u}, {0min})};
}
} // namespace

TEST_F(TestDiscDirectoryListing, TheMovieAndItsVersions)
{
  CTestDisc disc{MoviePlaylists()};
  EXPECT_EQ(Numbers({2}), List(disc, MOVIE + "root/main"));
  EXPECT_EQ(Numbers({2, 1}), List(disc, MOVIE + "root/main/all"));
  EXPECT_EQ(Numbers({2, 1}), List(disc, MOVIE + "root/titles"));
  EXPECT_EQ(Numbers({2, 1, 3}), List(disc, MOVIE + "root/titles/all"));
}

TEST_F(TestDiscDirectoryListing, EpisodesByTheDiscsName)
{
  CTestDisc disc{EpisodePlaylists()};
  EXPECT_EQ(Numbers({1}), List(disc, EPISODES + "root/episode/1/1"));
  EXPECT_EQ(Numbers({2}), List(disc, EPISODES + "root/episode/1/2"));
  EXPECT_EQ(Numbers({1, 2}), List(disc, EPISODES + "root/titles/episodes"));

  // Not on the disc, or no episode
  EXPECT_EQ(Numbers{}, List(disc, EPISODES + "root/episode/1/3"));
  EXPECT_EQ(Numbers{}, List(disc, EPISODES + "root/episode/2/1"));
  EXPECT_EQ(Numbers{}, List(disc, EPISODES + "root/episode/one"));
}

// The second playlist holds two episodes, which the scraper's length for one agrees with or doesn't
TEST_F(TestDiscDirectoryListing, AnEpisodesLengthIsTakenFromTheUrlAndNotLeftInIt)
{
  CTestDisc disc{
      {MakePlaylist(1u, 45min, {1u}, {0min, 20min}), MakePlaylist(2u, 90min, {2u}, {0min, 45min})}};
  const std::string episode{"bluray://%2fsomepath%2fShow%2fS01E01E02E03%2f/root/episode/1/3"};
  EXPECT_EQ(Numbers{}, List(disc, episode + "?duration=600"));

  CFileItemList items;
  EXPECT_TRUE(disc.GetDirectory(CURL{episode + "?duration=2700&title=Pilot"}, items));
  EXPECT_EQ(Numbers({2}), Listed(items));
  for (const auto& item : items)
    EXPECT_EQ(std::string::npos, item->GetPath().find('?')) << item->GetPath();
}

TEST_F(TestDiscDirectoryListing, ExtrasAreTheTitlesThatAreNotTheMovie)
{
  CTestDisc disc{MoviePlaylists()};
  disc.m_titlePlaylists = {3u, 2u};

  // The disc names none, which is no failure
  CFileItemList items;
  EXPECT_TRUE(disc.GetDirectory(CURL{MOVIE + "root/extras"}, items));
  EXPECT_TRUE(items.IsEmpty());

  EXPECT_EQ(Numbers({3}), List(disc, MOVIE + "root/extras/titles"));
}

TEST_F(TestDiscDirectoryListing, TheMenuIsOfferedWhereTheDiscHasOneAndAllTitlesWhereNotListed)
{
  CTestDisc disc{MoviePlaylists()};
  CFileItemList items;
  EXPECT_TRUE(disc.GetDirectory(CURL{MOVIE + "root/titles"}, items));
  EXPECT_TRUE(HasPath(items, MOVIE + "root/titles/all/"));
  EXPECT_FALSE(HasPath(items, MOVIE + "menu"));

  disc.m_menuSupport = true;
  items.Clear();
  EXPECT_TRUE(disc.GetDirectory(CURL{MOVIE + "root/titles/all"}, items));
  EXPECT_FALSE(HasPath(items, MOVIE + "root/titles/all/"));
  EXPECT_TRUE(HasPath(items, MOVIE + "menu"));

  // Neither is offered with the main title, which is asked for to be played
  items.Clear();
  EXPECT_TRUE(disc.GetDirectory(CURL{MOVIE + "root/main"}, items));
  EXPECT_EQ(1, items.Size());
}

TEST_F(TestDiscDirectoryListing, AnUnknownPathBelowRootListsNothing)
{
  CTestDisc disc{MoviePlaylists()};
  for (const char* path : {"root", "root/other", "root/titles/other", "root/main/other"})
  {
    CFileItemList items;
    EXPECT_FALSE(disc.GetDirectory(CURL{MOVIE + path}, items)) << path;
    EXPECT_TRUE(items.IsEmpty()) << path;
  }
}

TEST_F(TestDiscDirectoryListing, APathNotBelowRootIsTheFormatsToList)
{
  CTestDisc disc{MoviePlaylists()};
  CFileItemList items;
  EXPECT_TRUE(disc.GetDirectory(CURL{MOVIE + "BDMV/PLAYLIST/00001.mpls"}, items));
  EXPECT_EQ("BDMV/PLAYLIST/00001.mpls", disc.m_listed);
  EXPECT_EQ(0, disc.m_reads);
}

TEST_F(TestDiscDirectoryListing, ADiscIsReadOnceAndCachedAsItsType)
{
  CTestDisc disc{MoviePlaylists()};
  List(disc, MOVIE + "root/main");
  EXPECT_EQ(Numbers({2, 1, 3}), List(disc, MOVIE + "root/titles/all"));
  EXPECT_EQ(1, disc.m_reads);

  DiscType type{DiscType::UNKNOWN};
  std::string fingerprint;
  EXPECT_TRUE(m_cache->HasMaps(CURL{MOVIE}.GetHostName(), type, fingerprint));
  EXPECT_EQ(DiscType::BLURAY, type);

  // One nothing could be read from is asked again
  CTestDisc unread{{}};
  const std::string other{"bluray://%2fsomepath%2fOther%2f/root/main"};
  EXPECT_EQ(Numbers{}, List(unread, other));
  EXPECT_EQ(Numbers{}, List(unread, other));
  EXPECT_EQ(2, unread.m_reads);
}

TEST_F(TestDiscDirectoryListing, ADvdsTitlesHaveItsUrl)
{
  const std::string dvd{"dvd://%2fsomepath%2fMovie%2f/"};
  CTestDisc disc{MoviePlaylists(), DiscType::DVD};
  CFileItemList items;
  EXPECT_TRUE(disc.GetDirectory(CURL{dvd + "root/main"}, items));
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(dvd + "title/02", items[0]->GetPath());

  DiscType type{DiscType::UNKNOWN};
  std::string fingerprint;
  EXPECT_TRUE(m_cache->HasMaps(CURL{dvd}.GetHostName(), type, fingerprint));
  EXPECT_EQ(DiscType::DVD, type);
}
