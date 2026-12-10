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

  //! \return the id of the movie \p file, with \p cast
  int AddMovie(const std::string& file, const std::vector<SActorInfo>& cast)
  {
    CVideoInfoTag tag{KODI::TEST::VideoTag(m_db, "/videos/" + file)};
    tag.m_cast = cast;
    return m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{});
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

  //! Behind the connection's back, as nothing does during a scan: shows whether it looked again
  void RenameBehindItsBack(const std::string& from, const std::string& to)
  {
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE actor SET name = '%s' WHERE name = '%s'",
                                                  to.c_str(), from.c_str())));
  }

  //! Bob is written in what is then undone, and Carol takes the id he had: Bob must be found again
  void ExpectBobAndCarolApart()
  {
    const int carol{AddMovie("carol.mkv", {Actor("Carol")})};
    const int bob{AddMovie("bob.mkv", {Actor("Bob")})};
    EXPECT_EQ("Carol", ActorPlaying(carol, "Carol role"));
    EXPECT_EQ("Bob", ActorPlaying(bob, "Bob role"));
    EXPECT_EQ("2", Actors());
  }
};
} // unnamed namespace

TEST_F(TestVideoDatabaseActors, AnActorKeptIsNotLookedUpAgain)
{
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}), 0);
  RenameBehindItsBack("Alice", "Alicia");

  const int second{AddMovie("second.mkv", {Actor("Alice")})};

  EXPECT_EQ("Alicia", ActorPlaying(second, "Alice role"));
  EXPECT_EQ("1", Actors());
}

TEST_F(TestVideoDatabaseActors, AnActorIsLookedUpEachTimeWhereNoneAreKept)
{
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}), 0);
  RenameBehindItsBack("Alice", "Alicia");

  const int second{AddMovie("second.mkv", {Actor("Alice")})};

  EXPECT_EQ("Alice", ActorPlaying(second, "Alice role"));
  EXPECT_EQ("2", Actors());
}

TEST_F(TestVideoDatabaseActors, TheActorsKeptAreForgottenWhenTheKeepingEnds)
{
  {
    const CVideoDatabase::CKeepActors keep{m_db};
    ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}), 0);
  }
  RenameBehindItsBack("Alice", "Alicia");

  const int second{AddMovie("second.mkv", {Actor("Alice")})};

  EXPECT_EQ("Alice", ActorPlaying(second, "Alice role"));
}

TEST_F(TestVideoDatabaseActors, AKeptActorsArtThatChangedIsStillWritten)
{
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}), 0);
  ASSERT_GT(AddMovie("second.mkv", {Actor("Alice", "<thumb>two</thumb>", "two.jpg")}), 0);
  EXPECT_EQ("<thumb>two</thumb>", ArtUrls("Alice"));
  EXPECT_EQ("two.jpg", Thumb("Alice"));

  // As it was before, so the last written wins as without keeping
  ASSERT_GT(AddMovie("third.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}), 0);
  EXPECT_EQ("<thumb>one</thumb>", ArtUrls("Alice"));
  EXPECT_EQ("one.jpg", Thumb("Alice"));

  // None given leaves what there is
  ASSERT_GT(AddMovie("fourth.mkv", {Actor("Alice")}), 0);
  EXPECT_EQ("<thumb>one</thumb>", ArtUrls("Alice"));
  EXPECT_EQ("one.jpg", Thumb("Alice"));
}

TEST_F(TestVideoDatabaseActors, AnActorInsertedBeforeASavepointRolledBackToIsLookedUpAgain)
{
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_TRUE(m_db.BeginTransaction());
  ASSERT_TRUE(m_db.BeginSavepoint("video"));
  ASSERT_GT(AddMovie("undone.mkv", {Actor("Bob")}), 0);
  ASSERT_TRUE(m_db.RollbackToSavepoint("video"));

  ExpectBobAndCarolApart();
  EXPECT_TRUE(m_db.CommitTransaction());
}

TEST_F(TestVideoDatabaseActors, AnActorInsertedInATransactionRolledBackIsLookedUpAgain)
{
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_TRUE(m_db.BeginTransaction());
  ASSERT_GT(AddMovie("undone.mkv", {Actor("Bob")}), 0);
  m_db.RollbackTransaction();

  ExpectBobAndCarolApart();
}

TEST_F(TestVideoDatabaseActors, AnActorInsertedInATransactionWhoseCommitFailedIsLookedUpAgain)
{
  // A reference checked as the transaction is committed, which then fails
  ASSERT_TRUE(m_db.ExecuteQuery("PRAGMA foreign_keys=ON"));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE parent (id INTEGER PRIMARY KEY)"));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE child (idParent INTEGER REFERENCES parent(id) "
                                "DEFERRABLE INITIALLY DEFERRED)"));
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_TRUE(m_db.BeginTransaction());
  ASSERT_GT(AddMovie("undone.mkv", {Actor("Bob")}), 0);
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO child (idParent) VALUES (7)"));
  ASSERT_FALSE(m_db.CommitTransaction());
  ASSERT_TRUE(m_db.ExecuteQuery("PRAGMA foreign_keys=OFF"));

  ExpectBobAndCarolApart();
}

TEST_F(TestVideoDatabaseActors, AKeptActorIsFoundByANameDifferingInTheCaseOfAsciiLetters)
{
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice")}), 0);

  const int second{AddMovie("second.mkv", {Actor("ALICE")})};

  EXPECT_EQ("Alice", ActorPlaying(second, "ALICE role"));
  EXPECT_EQ("1", Actors());
}

TEST_F(TestVideoDatabaseActors, NamesDifferingInTheCaseOfOtherLettersAreTwoActorsAsInSqlite)
{
  const CVideoDatabase::CKeepActors keep{m_db};
  ASSERT_GT(AddMovie("first.mkv", {Actor("Zo\xc3\xab")}), 0);

  const int second{AddMovie("second.mkv", {Actor("ZO\xc3\x8b")})};

  // SQLite's NOCASE folds ASCII letters only
  EXPECT_EQ("ZO\xc3\x8b", ActorPlaying(second, "ZO\xc3\x8b role"));
  EXPECT_EQ("2", Actors());
}
