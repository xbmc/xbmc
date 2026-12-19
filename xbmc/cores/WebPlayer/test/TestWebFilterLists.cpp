/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/WebFilterLists.h"

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{

constexpr const char* FETCHED = "Thu, 01 Jan 2026 12:00:00 GMT";

} // unnamed namespace

TEST(TestWebFilterLists, TheExpiresLineNamesDays)
{
  EXPECT_EQ(ListExpiresSeconds("! Expires: 7 days\n||ads.example^\n"), 7 * 24 * 60 * 60);
}

TEST(TestWebFilterLists, TheExpiresLineNamesHours)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! Expires: 12 hours\n||ads.example^\n"), 12 * 60 * 60);
}

TEST(TestWebFilterLists, TheExpiresLineIsCaseInsensitive)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! expires: 1 day\n"), 24 * 60 * 60);
}

TEST(TestWebFilterLists, AListWithoutAnExpiresLineNamesNoPeriod)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n||ads.example^\n"), 0);
}

TEST(TestWebFilterLists, AnExpiresLineWithoutAValueNamesNoPeriod)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! Expires:\n"), 0);
}

TEST(TestWebFilterLists, AnExpiresLineWithAnUnknownUnitNamesNoPeriod)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! Expires: 2 weeks\n"), 0);
}

TEST(TestWebFilterLists, ExpiresSecondsLeftWithTimeLeft)
{
  const int64_t left = ExpiresSecondsLeft("Thu, 01 Jan 2026 18:00:00 GMT", FETCHED, "86400");
  EXPECT_EQ(left, 86400 - 6 * 60 * 60);
}

TEST(TestWebFilterLists, ExpiresSecondsLeftExactlyExpired)
{
  EXPECT_EQ(ExpiresSecondsLeft("Fri, 02 Jan 2026 12:00:00 GMT", FETCHED, "86400"), 0);
}

TEST(TestWebFilterLists, ExpiresSecondsLeftPastExpiry)
{
  EXPECT_EQ(ExpiresSecondsLeft("Sat, 03 Jan 2026 12:00:00 GMT", FETCHED, "86400"), -86400);
}

TEST(TestWebFilterLists, ExpiresSecondsLeftWithoutAnExpiresPeriod)
{
  EXPECT_EQ(ExpiresSecondsLeft("Thu, 01 Jan 2026 18:00:00 GMT", FETCHED, "0"), 0);
}

TEST(TestWebFilterLists, ExpiresSecondsLeftWithUnusableDates)
{
  EXPECT_EQ(ExpiresSecondsLeft("not a date", FETCHED, "86400"), 0);
  EXPECT_EQ(ExpiresSecondsLeft("Thu, 01 Jan 2026 12:00:00 GMT", "not a date", "86400"), 0);
}
