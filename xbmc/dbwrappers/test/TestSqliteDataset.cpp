/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dbwrappers/test/DatabaseTestUtils.h"
#include "video/VideoDatabase.h"

#include <memory>

#include <gtest/gtest.h>
#include <sqlite3.h>

TEST(TestSqliteDataset, ConfiguresPageCacheAndSoftHeapLimit)
{
  CConnectedTestDatabase<CVideoDatabase> db{"TestSqliteDatasetLimits"};

  EXPECT_EQ(2048, db.Get().GetSingleValueInt("SELECT cache_size FROM pragma_cache_size"));
  EXPECT_EQ(2048, db.Get().GetSingleValueInt("SELECT cache_size FROM pragma_default_cache_size"));
  EXPECT_EQ(32 * 1024 * 1024, sqlite3_soft_heap_limit64(-1));

  // SQLite reports the larger of cache_size and cache_spill
  ASSERT_TRUE(db.Get().ExecuteQuery("PRAGMA cache_size=1"));
  EXPECT_EQ(2047, db.Get().GetSingleValueInt("SELECT cache_spill FROM pragma_cache_spill"));

  // Connections opened outside SqliteDatabase (e.g. Python add-ons) inherit cache_spill too
  sqlite3* rawDb{nullptr};
  const int openRc =
      sqlite3_open_v2(":memory:", &rawDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
  const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> rawDbGuard(rawDb, &sqlite3_close);
  ASSERT_EQ(SQLITE_OK, openRc);
  ASSERT_EQ(SQLITE_OK, sqlite3_exec(rawDb, "PRAGMA cache_size=1;", nullptr, nullptr, nullptr));

  sqlite3_stmt* stmt{nullptr};
  ASSERT_EQ(SQLITE_OK, sqlite3_prepare_v2(rawDb, "SELECT cache_spill FROM pragma_cache_spill", -1,
                                          &stmt, nullptr));
  const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmtGuard(stmt,
                                                                             &sqlite3_finalize);
  ASSERT_EQ(SQLITE_ROW, sqlite3_step(stmt));
  EXPECT_EQ(2047, sqlite3_column_int(stmt, 0));
}
