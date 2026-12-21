/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebChannelBody.h"

#include <string>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

using namespace KODI::WEB;

TEST(TestWebChannelBody, ReadsWhatWasWritten)
{
  const std::string body("a\0\xff<html/>", 10);
  const auto fd = WriteWebChannelBody(body);
  ASSERT_NE(static_cast<int>(fd), -1);

  EXPECT_EQ(ReadWebChannelBody(fd, body.size()), body);
}

TEST(TestWebChannelBody, ReadsAnEmptyBody)
{
  const auto fd = WriteWebChannelBody({});
  ASSERT_NE(static_cast<int>(fd), -1);

  EXPECT_EQ(ReadWebChannelBody(fd, 0), std::string{});
}

TEST(TestWebChannelBody, SealsTheMemfd)
{
  const auto fd = WriteWebChannelBody("body");
  ASSERT_NE(static_cast<int>(fd), -1);

  EXPECT_EQ(fcntl(fd, F_GET_SEALS), F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
  EXPECT_EQ(write(fd, "x", 1), -1);
  EXPECT_EQ(ftruncate(fd, 0), -1);
}

TEST(TestWebChannelBody, RejectsASizeBeyondTheMemfd)
{
  const auto fd = WriteWebChannelBody("body");
  ASSERT_NE(static_cast<int>(fd), -1);

  EXPECT_FALSE(ReadWebChannelBody(fd, 5).has_value());
}
