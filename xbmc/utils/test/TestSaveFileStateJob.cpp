/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "utils/SaveFileStateJob.h"
#include "video/VideoInfoTag.h"

#include <gtest/gtest.h>

// Playback reads a disc's state back by its label and serial, not by the drive's files
TEST(TestSaveFileStateJob, ADvdIsTrackedByTheDisc)
{
  CFileItem item{"/media/dvd/VIDEO_TS/VIDEO_TS.IFO", false};
  item.GetVideoInfoTag()->m_strFileNameAndPath = "removable://FILM_1234";

  EXPECT_EQ("removable://FILM_1234", CSaveFileState::ProgressTrackingFileOf(item));
}
