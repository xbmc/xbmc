/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/RandomToken.h"

#include <string>

#include <gtest/gtest.h>

using namespace KODI::UTILITY;

namespace
{
int CountingBytes(unsigned char* buffer, int size)
{
  for (int i = 0; i < size; ++i)
    buffer[i] = static_cast<unsigned char>(i * 17);
  return 1;
}

int FailingGenerator(unsigned char* buffer, int size)
{
  return 0;
}

int ErringGenerator(unsigned char* buffer, int size)
{
  return -1;
}
} // unnamed namespace

TEST(TestRandomToken, IsSixteenBytesInLowerCaseHexadecimal)
{
  const std::string token = RandomToken();

  EXPECT_EQ(token.size(), 32U);
  EXPECT_EQ(token.find_first_not_of("0123456789abcdef"), std::string::npos) << token;
}

TEST(TestRandomToken, IsNewWithEveryCall)
{
  EXPECT_NE(RandomToken(), RandomToken());
}

TEST(TestRandomToken, IsTheBytesOfTheGeneratorInHexadecimal)
{
  EXPECT_EQ(RandomToken(CountingBytes), "00112233445566778899aabbccddeeff");
}

TEST(TestRandomToken, IsEmptyWhereTheGeneratorFails)
{
  EXPECT_EQ(RandomToken(FailingGenerator), "");
  EXPECT_EQ(RandomToken(ErringGenerator), "");
}

TEST(TestRandomToken, MatchesOnlyItself)
{
  const std::string token = RandomToken();

  EXPECT_TRUE(RandomTokenMatches(token, token));
  EXPECT_FALSE(RandomTokenMatches(token, RandomToken()));
  EXPECT_FALSE(RandomTokenMatches(token, token.substr(1)));
  EXPECT_FALSE(RandomTokenMatches(token, token + "0"));
  EXPECT_FALSE(RandomTokenMatches(token, ""));
}

TEST(TestRandomToken, AnEmptyTokenMatchesNothing)
{
  EXPECT_FALSE(RandomTokenMatches("", ""));
  EXPECT_FALSE(RandomTokenMatches("", "0"));
}
