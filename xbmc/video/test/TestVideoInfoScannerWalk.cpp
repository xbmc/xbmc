/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dbwrappers/test/DatabaseTestUtils.h"
#include "filesystem/File.h"
#include "scan/ScanWalk.h"
#include "video/VideoInfoScannerWalk.h"

#include <string>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

// The rows stored in a transaction rolled back are forgotten, so that the table has the folders as
// the database has them
TEST(TestVideoInfoScannerWalk, TheRecordsStoredInATransactionRolledBackAreForgotten)
{
  const DatabaseSettings settings{TestDatabaseSettings()};
  const std::string name{"TestVideoInfoScannerWalkRecords"};
  XFILE::CFile::Delete(settings.host + name + ".db");
  CVideoDatabase db;
  ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED, db.Connect(name, settings, true));
  const std::string source{"smb://host/TV/"};
  ASSERT_GT(db.AddPath(source), 0);
  const std::string show{source + "Show/"};
  const std::string season{show + "Season 1/"};
  const KODI::SCAN::FolderRecord record{.cfg = "cfg", .mtime = 1, .digest = "digest"};
  CScanPathTable table{db};
  table.Load(source);

  ASSERT_TRUE(db.BeginTransaction());
  {
    const CScanPathTable::CStoring storing{table};
    table.Store(season, record);
    ASSERT_GT(table.PathId(season), 0);
    db.RollbackTransaction();
  }

  EXPECT_EQ(-1, table.PathId(season));
  EXPECT_EQ(-1, table.PathId(show));
  EXPECT_FALSE(table.Record(season));

  // Stored again, each folder is added again, linked to the folder holding it
  ASSERT_TRUE(db.BeginTransaction());
  {
    CScanPathTable::CStoring storing{table};
    table.Store(season, record);
    ASSERT_TRUE(db.CommitTransaction());
    storing.Keep();
  }
  EXPECT_EQ(db.GetPathId(season), table.PathId(season));
  EXPECT_GT(table.PathId(show), 0);
  EXPECT_EQ(table.PathId(show),
            db.GetSingleValueInt(
                db.PrepareSQL("SELECT idParentPath FROM path WHERE strPath='%s'", season.c_str())));
  ASSERT_TRUE(table.Record(season));
  EXPECT_EQ("digest", table.Record(season)->digest);

  db.Close();
  XFILE::CFile::Delete(settings.host + name + ".db");
}
