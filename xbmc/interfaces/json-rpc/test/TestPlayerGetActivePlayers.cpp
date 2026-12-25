/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"
#include "interfaces/json-rpc/PlayerOperations.h"
#include "web/WebTypes.h"

#include <iterator>
#include <set>
#include <string>

#include <gtest/gtest.h>

using namespace JSONRPC;

TEST(TestPlayerGetActivePlayers, NamesTheWebPlayerByItsOwnPlayerType)
{
  EXPECT_STREQ(CPlayerOperations::ActivePlayerType(Video | Web), "web");
  EXPECT_STREQ(CPlayerOperations::ActivePlayerType(Video), "internal");
  EXPECT_STREQ(CPlayerOperations::ActivePlayerType(Video | External), "external");
  EXPECT_STREQ(CPlayerOperations::ActivePlayerType(Audio | Remote), "remote");
}

TEST(TestPlayerGetActivePlayers, TheSchemaAllowsEveryPlayerTypeItReports)
{
  const CVariant method = ShippedDefinition(
      JSONRPC_SERVICE_METHODS, std::size(JSONRPC_SERVICE_METHODS), "Player.GetActivePlayers");
  const std::set<std::string> declared =
      EnumValues(method["returns"]["items"]["properties"]["playertype"]);

  const int reported[] = {Video, Video | External, Video | Remote, Video | Web};
  for (const int players : reported)
    EXPECT_TRUE(declared.contains(CPlayerOperations::ActivePlayerType(players)))
        << CPlayerOperations::ActivePlayerType(players);
}

TEST(TestPlayerGetActivePlayers, ListsAWebPageByItsMedia)
{
  EXPECT_EQ(Audio | Web, CPlayerOperations::WebActivePlayers({false, true, true}));
  EXPECT_EQ(Audio | Web, CPlayerOperations::WebActivePlayers({false, true, false}));
  EXPECT_EQ(Video | Web, CPlayerOperations::WebActivePlayers({true, true, true}));
  EXPECT_EQ(Video | Web, CPlayerOperations::WebActivePlayers({true, false, false}));
  EXPECT_EQ(Video | Web, CPlayerOperations::WebActivePlayers({false, false, false}));
  EXPECT_STREQ("web", CPlayerOperations::ActivePlayerType(
                          CPlayerOperations::WebActivePlayers({false, true, true})));
}

TEST(TestPlayerGetActivePlayers, GivesAWebPageTheSpeedOfItsMedia)
{
  EXPECT_EQ(1, CPlayerOperations::WebPlayerSpeed({true, false, true}));
  EXPECT_EQ(1, CPlayerOperations::WebPlayerSpeed({false, true, true}));
  EXPECT_EQ(0, CPlayerOperations::WebPlayerSpeed({true, true, false}));
  EXPECT_EQ(0, CPlayerOperations::WebPlayerSpeed({false, false, false}));
}
