/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "ServiceBroker.h"
#include "test/TestLibrary.h"
#include "video/VideoDatabase.h"
#include "video/VideoLibrary.h"

#include <memory>
#include <string>
#include <thread>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
//! The connection a lookup on the calling thread runs on, to be compared while one is lent only
CVideoDatabase* ConnectionOfALookup()
{
  return LIBRARY::WithDatabase([](CVideoDatabase& db) { return &db; });
}

//! The movies in the library, as a lookup on the calling thread finds them
std::string Movies()
{
  return LIBRARY::WithDatabase([](CVideoDatabase& db)
                               { return db.GetSingleValue("SELECT COUNT(*) FROM movie"); });
}

class TestVideoLibrary : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_initialisedDatabases = !CServiceBroker::GetDatabaseManager().CanOpen("MyVideos");
    m_library = std::make_unique<CTestLibrary>("TestVideoLibrary");
  }

  void TearDown() override
  {
    m_library.reset();
    // Left as found: the scanner's tests rely on the library being unavailable to the code they
    // reach
    if (m_initialisedDatabases)
      CServiceBroker::GetDatabaseManager().Deinitialize();
  }

  std::unique_ptr<CTestLibrary> m_library;
  bool m_initialisedDatabases{false};
};
} // namespace

TEST_F(TestVideoLibrary, ALookupOpensAConnectionOfItsOwnWhereNoneIsLent)
{
  EXPECT_EQ("0", Movies());
  ASSERT_GT(m_library->AddMovie("Movie"), 0);
  EXPECT_EQ("1", Movies());
}

// As a scan's threads look the library up for each disc of episodes they list
TEST_F(TestVideoLibrary, TheLookupsOfAThreadLentAConnectionAllRunOnIt)
{
  const LIBRARY::CThreadConnection lent;
  CVideoDatabase* const connection{ConnectionOfALookup()};
  ASSERT_NE(nullptr, connection);
  EXPECT_EQ(connection, ConnectionOfALookup());
  EXPECT_EQ("0", Movies());
}

// Kept open, it sees what is committed meanwhile, as a connection opened for each lookup does, but
// not what another connection holds in a transaction still open, as the scan's does
TEST_F(TestVideoLibrary, ALentConnectionSeesWhatIsCommittedWhileItIsKept)
{
  const LIBRARY::CThreadConnection lent;
  EXPECT_EQ("0", Movies());
  ASSERT_GT(m_library->AddMovie("Committed"), 0);
  EXPECT_EQ("1", Movies());

  CVideoDatabase& writer{m_library->Video()};
  writer.BeginTransaction();
  ASSERT_GT(m_library->AddMovie("Uncommitted"), 0);
  EXPECT_EQ("1", Movies());
  ASSERT_TRUE(writer.CommitTransaction());
  EXPECT_EQ("2", Movies());
}

TEST_F(TestVideoLibrary, OnlyTheThreadLentAConnectionUsesIt)
{
  const LIBRARY::CThreadConnection lent;
  CVideoDatabase* const connection{ConnectionOfALookup()};
  bool apart{false};
  std::thread{[connection, &apart]
              {
                apart = LIBRARY::WithDatabase([connection](CVideoDatabase& db)
                                              { return &db != connection; });
              }}
      .join();
  EXPECT_TRUE(apart);
}

TEST_F(TestVideoLibrary, ALookupWithinALookupOpensAConnectionOfItsOwn)
{
  const LIBRARY::CThreadConnection lent;
  CVideoDatabase* const connection{ConnectionOfALookup()};
  const bool apart{LIBRARY::WithDatabase(
      [connection](CVideoDatabase& outer)
      {
        return &outer == connection && LIBRARY::WithDatabase([connection](CVideoDatabase& inner)
                                                             { return &inner != connection; });
      })};
  EXPECT_TRUE(apart);
  // Free again once the outer lookup is done
  EXPECT_EQ(connection, ConnectionOfALookup());
}
