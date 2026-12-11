/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoDatabaseTestBase.h"
#include "test/TestLibrary.h"
#include "utils/Artwork.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoTag.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
SActorInfo Actor(const std::string& name, const std::string& role)
{
  SActorInfo actor;
  actor.strName = name;
  actor.strRole = role;
  return actor;
}

/*!
 * \brief The links of an item to its people and values, each written once however often the item
 * lists it, and however often the item is written. Test names stay short enough to name a MySQL
 * database after.
 */
class TestVideoDatabaseLinks : public VideoDatabaseTestBase
{
protected:
  TestVideoDatabaseLinks() : VideoDatabaseTestBase("TestVideoDatabaseLinks", "/videos/") {}

  //! The rows of \p table linking the item to anything
  int Links(const std::string& table, int mediaId, const std::string& mediaType) const
  {
    return m_db.GetSingleValueInt(
        m_db.PrepareSQL("SELECT count(*) FROM %s WHERE media_id = %i AND media_type = '%s'",
                        table.c_str(), mediaId, mediaType.c_str()));
  }

  //! The links of the item to \p name in \p role
  int RoleLinks(const std::string& name,
                const std::string& role,
                int mediaId,
                const std::string& mediaType) const
  {
    return m_db.GetSingleValueInt(m_db.PrepareSQL(
        "SELECT count(*) FROM actor_link JOIN actor ON actor.actor_id = actor_link.actor_id "
        "WHERE actor.name = '%s' AND actor_link.role = '%s' AND actor_link.media_id = %i AND "
        "actor_link.media_type = '%s'",
        name.c_str(), role.c_str(), mediaId, mediaType.c_str()));
  }

  CVideoInfoTag Tag(const std::string& file)
  {
    return KODI::TEST::VideoTag(m_db, "/videos/" + file);
  }
};
} // unnamed namespace

TEST_F(TestVideoDatabaseLinks, AnActorListedTwiceInOneRoleIsLinkedOnce)
{
  CVideoInfoTag tag{Tag("movie.mkv")};
  tag.m_cast = {Actor("Alice", "Ann"), Actor("Alice", "Ann")};

  const int idMovie{m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{})};

  ASSERT_GT(idMovie, 0);
  EXPECT_EQ(1, Links("actor_link", idMovie, "movie"));
}

TEST_F(TestVideoDatabaseLinks, AnActorListedInTwoRolesIsLinkedInEach)
{
  CVideoInfoTag tag{Tag("movie.mkv")};
  tag.m_cast = {Actor("Alice", "Ann"), Actor("Alice", "Bea")};

  const int idMovie{m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{})};

  ASSERT_GT(idMovie, 0);
  EXPECT_EQ(2, Links("actor_link", idMovie, "movie"));
  EXPECT_EQ(1, RoleLinks("Alice", "Ann", idMovie, "movie"));
  EXPECT_EQ(1, RoleLinks("Alice", "Bea", idMovie, "movie"));
}

TEST_F(TestVideoDatabaseLinks, AValueListedTwiceIsLinkedOnce)
{
  CVideoInfoTag tag{Tag("movie.mkv")};
  tag.SetGenre({"Drama", "Drama"});
  tag.SetStudio({"Studio", "Studio"});
  tag.SetCountry({"Land", "Land"});
  tag.SetTags({"Tag", "Tag"});
  tag.SetDirector({"Jane", "Jane"});
  tag.SetWritingCredits({"Joan", "Joan"});

  const int idMovie{m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{})};

  ASSERT_GT(idMovie, 0);
  for (const char* table :
       {"genre_link", "studio_link", "country_link", "tag_link", "director_link", "writer_link"})
  {
    EXPECT_EQ(1, Links(table, idMovie, "movie")) << table;
  }
}

TEST_F(TestVideoDatabaseLinks, AnEpisodeWrittenAgainKeepsOneOfEachLink)
{
  const int idShow{KODI::TEST::AddTvShow(m_db, "Show", {"/tv/show/"})};
  ASSERT_GT(idShow, 0);
  CVideoInfoTag tag{KODI::TEST::VideoTag(m_db, "/tv/show/s01e01.mkv")};
  tag.m_iSeason = 1;
  tag.m_iEpisode = 1;
  tag.m_cast = {Actor("Alice", "Ann"), Actor("Bob", "Ben")};
  tag.SetDirector({"Jane"});
  tag.SetWritingCredits({"Joan"});
  const int idEpisode{m_db.SetDetailsForEpisode(tag, KODI::ART::Artwork{}, idShow)};
  ASSERT_GT(idEpisode, 0);

  // Its links are kept as it is written again: each is there already
  ASSERT_EQ(idEpisode, m_db.SetDetailsForEpisode(tag, KODI::ART::Artwork{}, idShow, idEpisode));

  EXPECT_EQ(2, Links("actor_link", idEpisode, "episode"));
  EXPECT_EQ(1, Links("director_link", idEpisode, "episode"));
  EXPECT_EQ(1, Links("writer_link", idEpisode, "episode"));
}

TEST_F(TestVideoDatabaseLinks, AMusicVideoArtistListedTwiceIsLinkedOnce)
{
  CVideoInfoTag tag{Tag("song.mkv")};
  tag.SetArtist({"Singer", "Singer"});

  const int idMVideo{m_db.SetDetailsForMusicVideo(tag, KODI::ART::Artwork{})};

  ASSERT_GT(idMVideo, 0);
  EXPECT_EQ(1, Links("actor_link", idMVideo, "musicvideo"));
}

TEST_F(TestVideoDatabaseLinks, AMusicVideoArtistInItsCastIsLinkedOnce)
{
  CVideoInfoTag tag{Tag("song.mkv")};
  tag.SetArtist({"Singer"});
  tag.m_cast = {Actor("Singer", "Lead")};

  const int idMVideo{m_db.SetDetailsForMusicVideo(tag, KODI::ART::Artwork{})};

  ASSERT_GT(idMVideo, 0);
  // The artist's row is the cast's, with its role
  EXPECT_EQ(1, Links("actor_link", idMVideo, "musicvideo"));
  EXPECT_EQ(1, RoleLinks("Singer", "Lead", idMVideo, "musicvideo"));
}
