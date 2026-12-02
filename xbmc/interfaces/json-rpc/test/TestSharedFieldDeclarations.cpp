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

#include <map>
#include <string>

#include <gtest/gtest.h>

namespace
{

//! \brief Removes the prose from \p schema and every schema nested in it
void EraseDescriptions(CVariant& schema)
{
  if (schema.isArray())
  {
    for (auto item = schema.begin_array(); item != schema.end_array(); ++item)
    {
      EraseDescriptions(*item);
    }
    return;
  }
  if (!schema.isObject())
  {
    return;
  }

  schema.erase("description");
  for (auto member = schema.begin_map(); member != schema.end_map(); ++member)
  {
    // the members of "properties" are names, any of which may be "description"
    if (member->first != "properties")
    {
      EraseDescriptions(member->second);
      continue;
    }
    for (auto property = member->second.begin_map(); property != member->second.end_map();
         ++property)
    {
      EraseDescriptions(property->second);
    }
  }
}

//! \brief How each type declaring a property declares it, keyed by type name
std::map<std::string, std::string> DeclarationsOf(const std::string& property)
{
  std::map<std::string, std::string> declarations;

  for (const auto& [name, type] : JSONRPC::ShippedTypes())
  {
    // What a setter takes adds null, which leaves the value as it is
    const CVariant& properties{type["properties"]};
    if (!properties.isMember(property) || name.ends_with(".Set"))
    {
      continue;
    }

    // Two types may describe the same value differently in prose
    CVariant declaration{properties[property]};
    EraseDescriptions(declaration);

    declarations.emplace(name, JSONRPC::ToJson(declaration));
  }

  return declarations;
}

/*!
 A property carried by several types is one value with one meaning, so every
 type carrying it has to describe the same shape.
 */
void ExpectOneDeclaration(const std::string& property)
{
  const std::map<std::string, std::string> declarations{DeclarationsOf(property)};
  ASSERT_GT(declarations.size(), 1U) << "\"" << property << "\" is carried by fewer than two types";

  const auto& [firstType, firstDeclaration] = *declarations.begin();
  for (const auto& [type, declaration] : declarations)
  {
    EXPECT_EQ(firstDeclaration, declaration)
        << type << " declares \"" << property << "\" as " << declaration << ", while " << firstType
        << " declares it as " << firstDeclaration;
  }
}

} // unnamed namespace

TEST(TestSharedFieldDeclarations, GenreIsTheSameValueWhereverItIsCarried)
{
  ExpectOneDeclaration("genre");
}

TEST(TestSharedFieldDeclarations, ImdbNumberIsTheSameValueWhereverItIsCarried)
{
  ExpectOneDeclaration("imdbNumber");
}
