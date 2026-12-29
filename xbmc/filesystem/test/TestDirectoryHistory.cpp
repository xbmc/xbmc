/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/DirectoryHistory.h"

#include <gtest/gtest.h>

TEST(TestDirectoryHistory, UpdateCurrentFilterPathKeepsFilterWhenReturning)
{
  CDirectoryHistory history;
  const std::string root{"musicdb://"};
  const std::string albums{"musicdb://albums/"};
  const std::string filtered{albums + "?filter=example"};
  const std::string album{albums + "1/"};

  history.AddPath(root);
  history.AddPath(albums);
  history.UpdateCurrentFilterPath(albums, filtered);
  history.AddPath(album);

  EXPECT_EQ(history.RemoveParentPath(), album);
  EXPECT_EQ(history.GetParentPath(), albums);
  EXPECT_EQ(history.GetParentPath("", true), filtered);
  EXPECT_EQ(history.RemoveParentPath(), albums);
  EXPECT_EQ(history.GetParentPath(), root);
}

TEST(TestDirectoryHistory, UpdateCurrentFilterPathClearsOldFilter)
{
  CDirectoryHistory history;
  const std::string root{"musicdb://"};
  const std::string albums{"musicdb://albums/"};
  const std::string filtered{albums + "?filter=example"};
  const std::string album{albums + "1/"};

  history.AddPath(root);
  history.AddPath(albums, filtered);
  history.AddPath(album);
  EXPECT_EQ(history.RemoveParentPath(), album);
  EXPECT_EQ(history.GetParentPath("", true), filtered);

  // Both a bare directory path and an empty filter path are explicit clears.
  for (const std::string& cleared : {albums, std::string{}})
  {
    history.UpdateCurrentFilterPath(albums, filtered);
    history.UpdateCurrentFilterPath(albums, cleared);
    history.AddPath(album);
    EXPECT_EQ(history.RemoveParentPath(), album);
    EXPECT_EQ(history.GetParentPath(), albums);
    EXPECT_EQ(history.GetParentPath("", true), albums);
  }
  EXPECT_EQ(history.RemoveParentPath(), albums);
  EXPECT_EQ(history.GetParentPath(), root);
}

TEST(TestDirectoryHistory, UpdateCurrentFilterPathDoesNotReplaceDifferentEntry)
{
  CDirectoryHistory history;
  const std::string root{"musicdb://"};
  const std::string albums{"musicdb://albums/"};
  const std::string filtered{albums + "?filter=example"};
  const std::string album{albums + "1/"};

  history.UpdateCurrentFilterPath(albums, filtered);
  EXPECT_TRUE(history.GetParentPath().empty());
  history.AddPath(root);
  history.AddPath(albums, filtered);
  history.AddPath(album);
  history.UpdateCurrentFilterPath(albums, "");
  EXPECT_EQ(history.GetParentPath(), album);
  EXPECT_EQ(history.RemoveParentPath(), album);
  EXPECT_EQ(history.GetParentPath("", true), filtered);
  EXPECT_EQ(history.RemoveParentPath(), albums);
  EXPECT_EQ(history.GetParentPath(), root);
}
