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

#include <algorithm>
#include <string>
#include <utility>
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

  //! \return the actor playing \p role in the movie, as the library shows it
  SActorInfo ActorPlaying(int idMovie, const std::string& role)
  {
    CVideoInfoTag tag;
    EXPECT_TRUE(m_db.GetMovieInfo({}, tag, idMovie));
    const auto actor{std::ranges::find(tag.m_cast, role, &SActorInfo::strRole)};
    return actor != tag.m_cast.end() ? *actor : SActorInfo{};
  }
};
} // unnamed namespace

TEST_F(TestVideoDatabaseActors, ACachedActorIsNotLookedUpAgain)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice"), Actor("Bob")}, &actors), 0);
  // Wrong on purpose: Alice is taken for Bob only if the database isn't asked for her
  std::swap(actors.at("alice"), actors.at("bob"));

  const int second{AddMovie("second.mkv", {Actor("Alice")}, &actors)};

  EXPECT_EQ("Bob", ActorPlaying(second, "Alice role").strName);
}

TEST_F(TestVideoDatabaseActors, AnActorFoundInTheLibraryIsCachedToo)
{
  ASSERT_GT(AddMovie("before.mkv", {Actor("Alice"), Actor("Bob")}), 0);
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice"), Actor("Bob")}, &actors), 0);
  std::swap(actors.at("alice"), actors.at("bob"));

  const int second{AddMovie("second.mkv", {Actor("Alice")}, &actors)};

  EXPECT_EQ("Bob", ActorPlaying(second, "Alice role").strName);
}

TEST_F(TestVideoDatabaseActors, AnActorsArtIsWrittenEachTimeWithoutACache)
{
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}), 0);
  const int second{AddMovie("second.mkv", {Actor("Alice", "<thumb>two</thumb>", "two.jpg")})};

  const SActorInfo alice{ActorPlaying(second, "Alice role")};
  EXPECT_EQ("<thumb>two</thumb>", alice.thumbUrl.GetData());
  EXPECT_EQ("two.jpg", alice.thumb);
}

TEST_F(TestVideoDatabaseActors, ACachedActorsArtIsWrittenOnceUnlessItHadNone)
{
  CVideoDatabase::ActorCache actors;
  // A director is written without art
  ASSERT_GT(AddMovie("first.mkv", {}, &actors, {"Alice"}), 0);
  const int second{
      AddMovie("second.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}, &actors)};
  SActorInfo alice{ActorPlaying(second, "Alice role")};
  EXPECT_EQ("<thumb>one</thumb>", alice.thumbUrl.GetData());
  EXPECT_EQ("one.jpg", alice.thumb);

  const int third{
      AddMovie("third.mkv", {Actor("Alice", "<thumb>two</thumb>", "two.jpg")}, &actors)};
  alice = ActorPlaying(third, "Alice role");
  EXPECT_EQ("<thumb>one</thumb>", alice.thumbUrl.GetData());
  EXPECT_EQ("one.jpg", alice.thumb);
}

// As an nfo gives an actor where actor thumbnails aren't downloaded
TEST_F(TestVideoDatabaseActors, ACachedActorWrittenWithUrlsAloneIsGivenALaterThumb)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Alice", "<thumb>one</thumb>")}, &actors), 0);
  const int second{
      AddMovie("second.mkv", {Actor("Alice", "<thumb>two</thumb>", "two.jpg")}, &actors)};

  const SActorInfo alice{ActorPlaying(second, "Alice role")};
  EXPECT_EQ("<thumb>one</thumb>", alice.thumbUrl.GetData());
  EXPECT_EQ("two.jpg", alice.thumb);
}

// MySQL takes the two for one name, SQLite doesn't: either way the first art of each actor stays
TEST_F(TestVideoDatabaseActors, AnotherSpellingOfACachedActorLeavesItsFirstArt)
{
  const std::string name{"\xc3\x84nne"};
  CVideoDatabase::ActorCache actors;
  const int first{AddMovie("first.mkv", {Actor(name, "<thumb>one</thumb>", "one.jpg")}, &actors)};
  ASSERT_GT(AddMovie("second.mkv", {Actor("Anne", "<thumb>two</thumb>", "two.jpg")}, &actors), 0);
  ASSERT_GT(AddMovie("third.mkv", {Actor(name, "<thumb>three</thumb>", "three.jpg")}, &actors), 0);

  const SActorInfo actor{ActorPlaying(first, name + " role")};
  EXPECT_EQ("<thumb>one</thumb>", actor.thumbUrl.GetData());
  EXPECT_EQ("one.jpg", actor.thumb);
}

TEST_F(TestVideoDatabaseActors, ACachedActorsThumbThatCouldNotBeWrittenIsWrittenLater)
{
  CVideoDatabase::ActorCache actors;
  // Nothing but a missing table makes the write of a thumb fail
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE art RENAME TO art_away"));
  const int first{
      AddMovie("first.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}, &actors)};
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE art_away RENAME TO art"));
  ASSERT_EQ("", ActorPlaying(first, "Alice role").thumb);

  ASSERT_GT(AddMovie("second.mkv", {Actor("Alice", "<thumb>one</thumb>", "one.jpg")}, &actors), 0);

  EXPECT_EQ("one.jpg", ActorPlaying(first, "Alice role").thumb);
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

  EXPECT_EQ("Alice", ActorPlaying(second, "ALICE role").strName);
}

TEST_F(TestVideoDatabaseActors, NamesDifferingInTheCaseOfOtherLettersAreTwoActorsAsInSqlite)
{
  CVideoDatabase::ActorCache actors;
  ASSERT_GT(AddMovie("first.mkv", {Actor("Zo\xc3\xab")}, &actors), 0);

  const int second{AddMovie("second.mkv", {Actor("ZO\xc3\x8b")}, &actors)};

  // SQLite's NOCASE folds ASCII letters only
  EXPECT_EQ("ZO\xc3\x8b", ActorPlaying(second, "ZO\xc3\x8b role").strName);
}
