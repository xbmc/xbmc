/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "interfaces/json-rpc/JSONUtils.h"
#include "utils/JSONVariantParser.h"
#include "utils/Variant.h"

#include <limits>

#include <gtest/gtest.h>

using namespace JSONRPC;

namespace
{
class CTestJSONUtils : public CJSONUtils
{
public:
  using CJSONUtils::HandleLimits;
  using CJSONUtils::ParseLimits;
};

CVariant ParseParams(const char* json)
{
  CVariant params;
  EXPECT_TRUE(CJSONVariantParser::Parse(json, params));
  return params;
}
} // unnamed namespace

TEST(TestJSONUtils, LimitsBeyondInt32AreClampedToTheWindow)
{
  int start = -1;
  int end = -1;
  CVariant result;

  CTestJSONUtils::HandleLimits(ParseParams(R"({"limits":{"start":4294967295,"end":4294967295}})"),
                               result, 5, start, end);

  EXPECT_EQ(5, start);
  EXPECT_EQ(5, end);
  EXPECT_EQ(5, result["limits"]["total"].asInteger());
}

TEST(TestJSONUtils, LimitsInsideTheWindowAreUnchanged)
{
  int start = -1;
  int end = -1;
  CVariant result;

  CTestJSONUtils::HandleLimits(ParseParams(R"({"limits":{"start":1,"end":3}})"), result, 5, start,
                               end);

  EXPECT_EQ(1, start);
  EXPECT_EQ(3, end);
  EXPECT_EQ(5, result["limits"]["total"].asInteger());
}

TEST(TestJSONUtils, AZeroEndStillMeansTheWholeWindow)
{
  int start = -1;
  int end = -1;
  CVariant result;

  CTestJSONUtils::HandleLimits(ParseParams(R"({"limits":{"start":2,"end":0}})"), result, 5, start,
                               end);

  EXPECT_EQ(2, start);
  EXPECT_EQ(5, end);
}

TEST(TestJSONUtils, ParseLimitsClampsToInt32Max)
{
  int limitStart = -1;
  int limitEnd = -1;

  CTestJSONUtils::ParseLimits(ParseParams(R"({"limits":{"start":4294967295,"end":4294967295}})"),
                              limitStart, limitEnd);

  EXPECT_EQ(std::numeric_limits<int>::max(), limitStart);
  EXPECT_EQ(std::numeric_limits<int>::max(), limitEnd);
}

TEST(TestJSONUtils, ParseLimitsInsideInt32AreUnchanged)
{
  int limitStart = -1;
  int limitEnd = -1;

  CTestJSONUtils::ParseLimits(ParseParams(R"({"limits":{"start":2,"end":4}})"), limitStart,
                              limitEnd);

  EXPECT_EQ(2, limitStart);
  EXPECT_EQ(4, limitEnd);
}
