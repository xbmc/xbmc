/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/VideoProcessorSchedule.h"

#include <cmath>

#include <gtest/gtest.h>

namespace
{
// Timestamps of 23.976 fps film as Matroska stores them
double GetFilmPts(int picture)
{
  return DVD_MSEC_TO_TIME(std::round(picture * 1001.0 / 24.0));
}
} // namespace

TEST(TestVideoProcessorSchedule, OutputsAreEvenAndBetweenTheirSources)
{
  for (const int rate : {24, 48, 60})
  {
    CVideoProcessorSchedule schedule(rate * 1000.0 / 1001.0);
    schedule.Start(GetFilmPts(0));

    int outputs = 0;
    for (int i = 0; i < 24; ++i)
    {
      for (; schedule.IsDue(GetFilmPts(i + 1)); schedule.Advance(), ++outputs)
      {
        const double expected = outputs * 24.0 / rate - i;
        EXPECT_NEAR(DVD_MSEC_TO_TIME(outputs * 1001.0 / rate), schedule.Pts(), 1.0);
        EXPECT_NEAR(expected, schedule.Position(GetFilmPts(i), GetFilmPts(i + 1)), 0.03);
      }
    }
    EXPECT_EQ(rate, outputs);
  }
}
