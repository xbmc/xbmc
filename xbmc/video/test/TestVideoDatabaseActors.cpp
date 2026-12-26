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
//! An actor playing "<name> role", with \p urls as the actor's art_urls and \p thumb its thumb
SActorInfo Actor(const std::string& name,
                 const std::string& urls = "",
                 const std::string& thumb = "")
{
  SActorInfo actor;
  actor.strName = name;
  actor.strRole = name + " role";
  actor.thumbUrl.SetData(urls);
  actor.thumb = thumb;
  return actor;
}

class TestVideoDatabaseActors : public VideoDatabaseTestBase
{
protected:
  TestVideoDatabaseActors() : VideoDatabaseTestBase("TestVideoDatabaseActors", "/videos/") {}

  //! \return the id of the movie \p file, with \p cast and \p directors
  int AddMovie(const std::string& file,
               const std::vector<SActorInfo>& cast,
               CVideoDatabase::ActorCache* actors = nullptr,
               const std::vector<std::string>& directors = {})
  {
    CVideoInfoTag tag{KODI::TEST::VideoTag(m_db, "/videos/" + file)};
    tag.m_cast = cast;
    tag.m_director = directors;
    return m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{}, -1, actors);
  }

  //! The name of the actor the movie links to for \p role
  std::string ActorPlaying(int idMovie, const std::string& role) const
  {
    return m_db.GetSingleValue(m_db.PrepareSQL(
        "SELECT actor.name FROM actor_link JOIN actor ON actor.actor_id = actor_link.actor_id "
        "WHERE actor_link.media_id = %i AND actor_link.media_type = 'movie' "
        "AND actor_link.role = '%s'",
        idMovie, role.c_str()));
  }

  std::string ArtUrls(const std::string& name) const
  {
    return m_db.GetSingleValue(
        m_db.PrepareSQL("SELECT art_urls FROM actor WHERE name = '%s'", name.c_str()));
  }

  std::string Thumb(const std::string& name) const
  {
    return m_db.GetSingleValue(m_db.PrepareSQL(
        "SELECT art.url FROM art JOIN actor ON actor.actor_id = art.media_id "
        "WHERE art.media_type = 'actor' AND art.type = 'thumb' AND actor.name = '%s'",
        name.c_str()));
  }

  std::string Actors() const { return m_db.GetSingleValue("SELECT count(*) FROM actor"); }

  //! Behind the scan's back, as nothing does during a scan: shows whether it looked again
  void RenameBehindItsBack(const std::string& from, const std::string& to)
  {
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE actor SET name = '%s' WHERE name = '%s'",
                                                  to.c_str(), from.c_str())));
  }
};
} // unnamed namespace

TEST_F(TestVideoDatabaseActors, ACachedActorIsNotLookedUpAgain)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}, &actors), 0);
  RenameBehindItsBack("Alice", "Alicia");

  const int second{AddMovie("second.mkv", {Actor("Alice")}, &actors)};

  EXPECT_EQ("Alicia", ActorPlaying(second, "Alice role"));
  EXPECT_EQ("1", Actors());
}

TEST_F(TestVideoDatabaseActors, AnActorIsLookedUpEachTimeWithoutACache)
{
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}), 0);
  RenameBehindItsBack("Alice", "Alicia");

  const int second{AddMovie("second.mkv", {Actor("Alice")})};

  EXPECT_EQ("Alice", ActorPlaying(second, "Alice role"));
  EXPECT_EQ("2", Actors());
}

TEST_F(TestVideoDatabaseActors, ACachedActorsArtIsWrittenOnceUnlessItHadNone)
{
  CVideoDatabase::ActorCache actors;
  // A director is written without art
  ASSERT_GT(AddMovie("first.mkv", {}, &actors, {"Alice"}), 0);
  ASSERT_GT(AddMovie("second.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}, &actors), 0);
  EXPECT_EQ("<thumb>one</thumb>", ArtUrls("Alice"));
  EXPECT_EQ("one.jpg", Thumb("Alice"));

  ASSERT_GT(AddMovie("third.mkv", {Actor("Alice", "<thumb>two</thumb>", "two.jpg")}, &actors), 0);
  EXPECT_EQ("<thumb>one</thumb>", ArtUrls("Alice"));
  EXPECT_EQ("one.jpg", Thumb("Alice"));
}

// As an nfo gives an actor where actor thumbnails aren't downloaded
TEST_F(TestVideoDatabaseActors, ACachedActorWrittenWithUrlsAloneIsGivenALaterThumb)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice", "<thumb>one</thumb>")}, &actors), 0);
  ASSERT_GT(AddMovie("second.mkv", {Actor("Alice", "<thumb>two</thumb>", "two.jpg")}, &actors), 0);

  EXPECT_EQ("<thumb>one</thumb>", ArtUrls("Alice"));
  EXPECT_EQ("two.jpg", Thumb("Alice"));
}

// MySQL takes the two for one name, SQLite doesn't: either way the first art of each actor stays
TEST_F(TestVideoDatabaseActors, AnotherSpellingOfACachedActorLeavesItsFirstArt)
{
  const std::string name{"\xc3\x84nne"};
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor(name, "<thumb>one</thumb>", "one.jpg")}, &actors), 0);
  ASSERT_GT(AddMovie("second.mkv", {Actor("Anne", "<thumb>two</thumb>", "two.jpg")}, &actors), 0);
  ASSERT_GT(AddMovie("third.mkv", {Actor(name, "<thumb>three</thumb>", "three.jpg")}, &actors), 0);

  EXPECT_EQ("<thumb>one</thumb>", ArtUrls(name));
  EXPECT_EQ("one.jpg", Thumb(name));
}

TEST_F(TestVideoDatabaseActors, ACachedActorsThumbThatCouldNotBeWrittenIsWrittenLater)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE art RENAME TO art_away"));
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}, &actors), 0);
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE art_away RENAME TO art"));
  ASSERT_EQ("", Thumb("Alice"));

  ASSERT_GT(AddMovie("second.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}, &actors), 0);

  EXPECT_EQ("one.jpg", Thumb("Alice"));
  EXPECT_EQ("1", Actors());
}

TEST_F(TestVideoDatabaseActors, AnActorThatCouldNotBeWrittenEmptiesTheCache)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}, &actors), 0);
  ASSERT_EQ(1u, actors.size());
  ASSERT_TRUE(m_db.ExecuteQuery("DROP TABLE actor"));

  AddMovie("second.mkv", {Actor("Bob")}, &actors);

  EXPECT_TRUE(actors.empty());
}

TEST_F(TestVideoDatabaseActors, ACachedActorIsFoundByANameDifferingInTheCaseOfAsciiLetters)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}, &actors), 0);

  const int second{AddMovie("second.mkv", {Actor("ALICE")}, &actors)};

  EXPECT_EQ("Alice", ActorPlaying(second, "ALICE role"));
  EXPECT_EQ("1", Actors());
}

TEST_F(TestVideoDatabaseActors, NamesDifferingInTheCaseOfOtherLettersAreTwoActorsAsInSqlite)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Zo\xc3\xab")}, &actors), 0);

  const int second{AddMovie("second.mkv", {Actor("ZO\xc3\x8b")}, &actors)};

  // SQLite's NOCASE folds ASCII letters only
  EXPECT_EQ("ZO\xc3\x8b", ActorPlaying(second, "ZO\xc3\x8b role"));
  EXPECT_EQ("2", Actors());
}
