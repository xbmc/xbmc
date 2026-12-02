/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"
#include "ServiceDescription.h"
#include "utils/Variant.h"

#include <gtest/gtest.h>

using namespace JSONRPC;

//! \brief A property a caller can name has a declared value, and every declared value can be named
TEST(TestGUIPropertySchema, TheNamesAndTheValuesAgree)
{
  const CVariant names{ShippedType("GUI.Property.Name")};
  const CVariant values{ShippedType("GUI.Property.Value")};
  ASSERT_TRUE(names["enum"].isArray());
  ASSERT_FALSE(names["enum"].empty());
  ASSERT_TRUE(values["properties"].isObject());

  EXPECT_EQ(EnumValues(names), Keys(values["properties"]));
}

class TestGUIScreenAlignmentSchema : public ShippedServiceDescriptionTestBase
{
};

//! \brief Each parameter left out leaves its part of the tool as it is
TEST_F(TestGUIScreenAlignmentSchema, AnOmittedParameterReachesTheHandlerAsNull)
{
  CVariant output;
  ASSERT_EQ(OK, Call("GUI.SetScreenAlignment", R"({"ratios": [2.4]})", output));
  EXPECT_TRUE(output["show"].isNull());

  ASSERT_EQ(OK, Call("GUI.SetScreenAlignment", R"({"show": true})", output));
  EXPECT_TRUE(output["ratios"].isNull());

  ASSERT_EQ(OK, Call("GUI.SetScreenAlignment", R"({"show": false, "ratios": []})", output));
  EXPECT_TRUE(output["show"].isBoolean());
  EXPECT_TRUE(output["ratios"].isArray());
}
