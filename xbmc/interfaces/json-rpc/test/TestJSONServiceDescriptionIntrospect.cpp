/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"
#include "ServiceDescription.h"
#include "utils/StringUtils.h"

#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace JSONRPC;

class TestJSONServiceDescriptionIntrospect : public JSONServiceDescriptionTestBase
{
};

namespace
{
//! The member a "#/..." JSON pointer names in \p document, or nullptr when there is none
const CVariant* Resolve(const CVariant& document, const std::string& pointer)
{
  if (!pointer.starts_with("#/"))
  {
    return nullptr;
  }

  const CVariant* node{&document};
  for (std::string token : StringUtils::Split(pointer.substr(2), "/"))
  {
    StringUtils::Replace(token, "~1", "/");
    StringUtils::Replace(token, "~0", "~");
    if (!node->isObject() || !node->isMember(token))
    {
      return nullptr;
    }
    node = &(*node)[token];
  }
  return node;
}

//! Every "$ref" anywhere in \p value
void CollectRefs(const CVariant& value, std::vector<std::string>& refs)
{
  if (value.isObject())
  {
    for (auto member = value.begin_map(); member != value.end_map(); ++member)
    {
      if (member->first == "$ref" && member->second.isString())
      {
        refs.push_back(member->second.asString());
      }
      else
      {
        CollectRefs(member->second, refs);
      }
    }
  }
  else if (value.isArray())
  {
    for (auto item = value.begin_array(); item != value.end_array(); ++item)
    {
      CollectRefs(*item, refs);
    }
  }
}

void ExpectEveryRefResolves(const CVariant& result)
{
  std::vector<std::string> refs;
  CollectRefs(result, refs);
  ASSERT_FALSE(refs.empty());
  for (const std::string& ref : refs)
  {
    EXPECT_NE(nullptr, Resolve(result, ref)) << ref << " does not resolve inside the answer";
  }
}
} // unnamed namespace

TEST_F(TestJSONServiceDescriptionIntrospect, EveryReferenceResolvesInsideTheAnswer)
{
  AddShippedServiceDescription();

  ExpectEveryRefResolves(Introspect());
  ExpectEveryRefResolves(Introspect("VideoLibrary.GetItems"));
}

/*!
 A definition a parser gate rejects vanishes silently, so the counts of what
 reaches the Introspect output are exact.
 */
TEST_F(TestJSONServiceDescriptionIntrospect, EveryDefinitionSurvivesToIntrospect)
{
  AddShippedServiceDescription();

  const size_t typeCount = std::size(JSONRPC_SERVICE_TYPES);
  const size_t methodCount = std::size(JSONRPC_SERVICE_METHODS);
  const size_t notificationCount = std::size(JSONRPC_SERVICE_NOTIFICATIONS);

  const CVariant result{Introspect()};

  EXPECT_EQ(typeCount + RuntimeEnumNames().size(), result["$defs"].size());
  EXPECT_EQ(methodCount, result["methods"].size());
  EXPECT_EQ(notificationCount, result["notifications"].size());
  EXPECT_EQ(JSONRPC_STATUS_DESCRIPTIONS.size(), result["errors"].size());

  for (auto method = result["methods"].begin_map(); method != result["methods"].end_map(); ++method)
  {
    EXPECT_TRUE(method->second["errors"].isArray()) << method->first << " declares no errors";
    EXPECT_TRUE(method->second["reasons"].isObject()) << method->first << " declares no reasons";
  }
}

//! \brief A method's declared errors are served under it, with their descriptions
TEST_F(TestJSONServiceDescriptionIntrospect, DeclaredErrorsAreServedWithTheMethod)
{
  ASSERT_TRUE(AddTestMethod("Test.Errors", "[]", R"("errors": ["NotFound", "Unavailable"])"));

  const CVariant result{Introspect("Test.Errors")};

  const CVariant& errors = result["methods"]["Test.Errors"]["errors"];
  ASSERT_EQ(2u, errors.size());
  EXPECT_EQ("NotFound", errors[0].asString());
  EXPECT_EQ("Unavailable", errors[1].asString());

  EXPECT_EQ(2u, result["errors"].size());
  for (const char* name : {"NotFound", "Unavailable"})
  {
    ASSERT_TRUE(result["errors"].isMember(name)) << name;
    EXPECT_FALSE(result["errors"][name]["description"].asString().empty()) << name;
    EXPECT_TRUE(result["errors"][name]["hasData"].isBoolean()) << name;
  }
}

TEST_F(TestJSONServiceDescriptionIntrospect, AMethodDeclaringNoErrorsServesAnEmptyList)
{
  ASSERT_TRUE(AddTestMethod("Test.NoErrors", "[]", R"("errors": [])"));

  const CVariant result{Introspect("Test.NoErrors")};

  const CVariant& errors = result["methods"]["Test.NoErrors"]["errors"];
  EXPECT_TRUE(errors.isArray());
  EXPECT_EQ(0u, errors.size());
  EXPECT_EQ(0u, result["errors"].size());
}

//! \brief A method's declared reasons are served under it, under the error each comes with
TEST_F(TestJSONServiceDescriptionIntrospect, DeclaredReasonsAreServedWithTheMethod)
{
  ASSERT_TRUE(AddTestMethod("Test.Reasons", "[]", R"("errors": ["FailedToExecute", "NotFound"],
    "reasons": {"FailedToExecute": ["nothing-playing", "not-seekable"],
                "NotFound": ["nothing-playing"]})"));

  const CVariant result{Introspect("Test.Reasons")};

  const CVariant& reasons = result["methods"]["Test.Reasons"]["reasons"];
  ASSERT_EQ(2u, reasons.size());
  ASSERT_EQ(2u, reasons["FailedToExecute"].size());
  EXPECT_EQ("nothing-playing", reasons["FailedToExecute"][0].asString());
  EXPECT_EQ("not-seekable", reasons["FailedToExecute"][1].asString());
  ASSERT_EQ(1u, reasons["NotFound"].size());
  EXPECT_EQ("nothing-playing", reasons["NotFound"][0].asString());

  EXPECT_FALSE(result.isMember("reasons"));
}

TEST_F(TestJSONServiceDescriptionIntrospect, AMethodDeclaringNoReasonsServesAnEmptyMap)
{
  ASSERT_TRUE(
      AddTestMethod("Test.NoReasons", "[]", R"("errors": ["FailedToExecute"], "reasons": {})"));

  const CVariant result{Introspect("Test.NoReasons")};

  const CVariant& reasons = result["methods"]["Test.NoReasons"]["reasons"];
  EXPECT_TRUE(reasons.isObject());
  EXPECT_EQ(0u, reasons.size());
}

TEST_F(TestJSONServiceDescriptionIntrospect, AnUnknownReasonIsRejected)
{
  EXPECT_FALSE(AddTestMethod("Test.UnknownReason", "[]", R"("errors": ["FailedToExecute"],
    "reasons": {"FailedToExecute": ["no-such-reason"]})"));
}

TEST_F(TestJSONServiceDescriptionIntrospect, AReasonUnderAnUndeclaredErrorIsRejected)
{
  EXPECT_FALSE(AddTestMethod("Test.UndeclaredError", "[]", R"("errors": ["FailedToExecute"],
    "reasons": {"NotFound": ["nothing-playing"]})"));
}

TEST_F(TestJSONServiceDescriptionIntrospect, AnUnknownErrorNameIsRejected)
{
  EXPECT_FALSE(AddTestMethod("Test.Unknown", "[]", R"("errors": ["NoSuchError"])"));
}
