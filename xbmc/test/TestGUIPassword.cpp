/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIPassword.h"
#include "MediaSource.h"
#include "settings/MediaSourceSettings.h"

#include <vector>

#include <gtest/gtest.h>

using KODI::MEDIA::MediaSection;

TEST(TestGUIPassword, TheFilesOfALockedSourceNamedAsADiscAreLocked)
{
  std::vector<CMediaSource>& sources{
      CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)};
  const std::vector<CMediaSource> previous{sources};
  CMediaSource source;
  source.FromNameAndPaths("Films", {"/media/Disc 1/"});
  source.GetLockInfo().SetState(LOCK_STATE_LOCKED);
  sources = {source};

  const CGUIPassword password;
  for (const char* file : {"/media/Disc 1/Film.mkv", "/media/Disc 1/Film/Disc 2/Film.mkv",
                           "/media/Disc 1/BDMV/index.bdmv", "/media/Disc 1/VIDEO_TS/VIDEO_TS.IFO",
                           "/media/Disc 1/index.bdmv", "/media/Disc 1/VIDEO_TS.IFO",
                           "zip://%2fmedia%2fDisc%201%2fFilm.zip/Film.mkv"})
    EXPECT_FALSE(password.IsMediaFileUnlocked(MediaSection::VIDEO, file)) << file;
  EXPECT_TRUE(password.IsMediaFileUnlocked(MediaSection::VIDEO, "/media/Disc 2/Film.mkv"));

  sources = previous;
}
