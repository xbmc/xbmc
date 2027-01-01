/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDFactoryInputStream.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

TEST(TestDVDFactoryInputStream, StreamHasOnlyItsOwnFile)
{
  const CFileItem item{"https://example.com/episode.mkv", false};

  EXPECT_EQ(CDVDFactoryInputStream::GetFileAndExternalAudio(item),
            std::vector<std::string>{"https://example.com/episode.mkv"});
}

TEST(TestDVDFactoryInputStream, StreamGetsTheAudioItNames)
{
  CFileItem item{"https://example.com/episode.mkv", false};
  item.SetProperty("externalaudio:1", "https://example.com/episode.castellano.mka");
  item.SetProperty("externalaudio:2", "https://example.com/episode.commentary.mka");

  EXPECT_EQ(CDVDFactoryInputStream::GetFileAndExternalAudio(item),
            (std::vector<std::string>{"https://example.com/episode.mkv",
                                      "https://example.com/episode.castellano.mka",
                                      "https://example.com/episode.commentary.mka"}));
}

TEST(TestDVDFactoryInputStream, StreamForAnInputstreamAddonGetsNoNamedAudio)
{
  CFileItem item{"https://example.com/episode.mpd", false};
  item.SetProperty("externalaudio:1", "https://example.com/episode.castellano.mka");

  EXPECT_EQ(CDVDFactoryInputStream::GetFileAndExternalAudio(item, false),
            std::vector<std::string>{"https://example.com/episode.mpd"});
}
