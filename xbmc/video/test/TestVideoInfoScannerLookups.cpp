/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "guilib/Texture.h"
#include "imagefiles/ImageFileURL.h"
#include "scan/ScanLookups.h"
#include "test/TestUtils.h"
#include "utils/StreamDetails.h"
#include "video/Episode.h"
#include "video/VideoGeneratedImageFileLoader.h"
#include "video/VideoInfoScannerLookups.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

// A disc's episodes are added together, so it is read once, in the turn of the first of them
TEST(TestVideoInfoScannerLookups, TheDiscsOfAShowAreReadInTheOrderItsEpisodesAreAdded)
{
  const auto episode{[](const std::string& path, int season, int number)
                     {
                       EPISODE file{season, number};
                       file.strPath = path;
                       return file;
                     }};
  const EPISODELIST files{episode("/tv/Show/Season 1/A S01E01E02.iso", 1, 1),
                          episode("/tv/Show/Season 1/A S01E01E02.iso", 1, 2),
                          episode("/tv/Show/Season 1/Show S01E03.mkv", 1, 3),
                          episode("/tv/Show/Season 2/Show.S02E01/BDMV/index.bdmv", 2, 1),
                          episode("/tv/Show/Specials/Show 2023-11-05.iso", -1, -1),
                          episode("/tv/Show/Season 2/B S02E02.iso", 2, 2),
                          episode("/tv/Show/Season 1/A S01E01E02.iso", 1, 1)};
  std::vector<const EPISODE*> toAdd;
  std::ranges::transform(files, std::back_inserter(toAdd),
                         [](const EPISODE& file) { return &file; });

  EXPECT_EQ((std::vector<std::string>{files[0].strPath, files[3].strPath, files[4].strPath,
                                      files[5].strPath}),
            EpisodeDiscs(toAdd));
}

// A scan's probe, which opens the file without the file cache, finds what any other probe does
TEST(TestVideoInfoScannerLookups, AScanProbeFindsTheStreamsAnotherProbeFinds)
{
  const std::string file{
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv")};
  CFileItem plain{file, false};
  CFileItem scanned{file, false};
  CStreamDetails probed;
  ASSERT_TRUE(CDVDFileInfo::GetFileStreamDetails(&plain));
  ASSERT_TRUE(CScanProbe::GetFileStreamDetails(&scanned, 0, &probed));

  const CStreamDetails& expected{plain.GetVideoInfoTag()->m_streamDetails};
  EXPECT_EQ(expected.GetVideoCodec(), scanned.GetVideoInfoTag()->m_streamDetails.GetVideoCodec());
  EXPECT_EQ(expected.GetVideoWidth(), probed.GetVideoWidth());
  EXPECT_EQ(expected.GetVideoDuration(), probed.GetVideoDuration());

  int plainDuration{0};
  int scannedDuration{0};
  ASSERT_TRUE(CDVDFileInfo::GetFileDuration(file, plainDuration));
  ASSERT_TRUE(CScanProbe::GetFileDuration(file, scannedDuration));
  EXPECT_EQ(plainDuration, scannedDuration);
}

namespace
{
//! Probes of the video being added that take every turn, and hold them until let go
class CHeldProbes
{
public:
  explicit CHeldProbes(const std::string& file = "/videos/held.mkv")
  {
    const size_t count{KODI::SCAN::CScanProbes::ProbesAtOnce()};
    for (size_t probe = 0; probe < count; ++probe)
      m_probes.emplace_back([this, file]
                            { KODI::SCAN::CScanProbes::Run(file, [this] { return Hold(); }); });
    std::unique_lock guard(m_lock);
    m_held = m_changed.wait_for(guard, std::chrono::seconds(5),
                                [this, count] { return m_holding == count; });
  }
  ~CHeldProbes()
  {
    LetGo(m_probes.size());
    for (std::thread& probe : m_probes)
      probe.join();
  }
  CHeldProbes(const CHeldProbes&) = delete;
  CHeldProbes& operator=(const CHeldProbes&) = delete;

  //! Whether every turn is held
  bool Held() const { return m_held; }
  //! Lets \p count of them end, and give their turns back
  void LetGo(size_t count = 1)
  {
    {
      std::unique_lock guard(m_lock);
      m_letGo += count;
    }
    m_changed.notify_all();
  }

private:
  bool Hold()
  {
    std::unique_lock guard(m_lock);
    ++m_holding;
    m_changed.notify_all();
    if (m_changed.wait_for(guard, std::chrono::seconds(30), [this] { return m_letGo > 0; }))
      --m_letGo;
    return true;
  }

  std::mutex m_lock;
  std::condition_variable m_changed;
  size_t m_holding{0};
  size_t m_letGo{0};
  bool m_held{false};
  std::vector<std::thread> m_probes;
};
} // namespace

// A thumb decoded from a video's frame while a scan runs, as the GUI asks for one, doesn't wait for
// the scan's probes
TEST(TestVideoInfoScannerLookups, AThumbDecodedDuringAScanDoesntWaitForItsProbes)
{
  const IMAGE_FILES::CImageFileURL thumb{IMAGE_FILES::URLFromFile("/videos/thumb.mkv", "video")};
  const CVideoGeneratedImageFileLoader loader;
  const KODI::SCAN::CScanProbes::CScanning scanning;
  CHeldProbes held;
  ASSERT_TRUE(held.Held());
  std::future<void> decoding{
      std::async(std::launch::async, [&loader, &thumb] { static_cast<void>(loader.Load(thumb)); })};

  EXPECT_EQ(std::future_status::ready, decoding.wait_for(std::chrono::seconds(5)));
  held.LetGo(KODI::SCAN::CScanProbes::ProbesAtOnce());
}
