/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/UDFContext.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"

#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
std::string Image()
{
  return XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso");
}

//! Mounts the image's volume and lets go of it at once, as a single open does
void MountAndLetGo(const std::string& image)
{
  ASSERT_NE(nullptr, CUDFContext::Get(image));
}
} // namespace

// An image is mounted without holding up the mounts of others, so threads asking for it at once may
// each mount it, and still all get the one volume
TEST(TestUDFContext, AnImageAskedForByThreadsAtOnceIsOneVolume)
{
  const std::string image{XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso")};
  constexpr size_t count{8};
  std::promise<void> go;
  const std::shared_future<void> started{go.get_future().share()};
  std::vector<std::shared_ptr<CUDFContext>> volumes(count);
  std::vector<std::thread> threads;
  for (size_t i = 0; i < count; ++i)
  {
    threads.emplace_back(
        [&volumes, &image, started, i]
        {
          started.wait();
          volumes[i] = CUDFContext::Get(image);
        });
  }
  go.set_value();
  for (std::thread& thread : threads)
    thread.join();

  ASSERT_NE(nullptr, volumes[0]);
  for (const std::shared_ptr<CUDFContext>& volume : volumes)
    EXPECT_EQ(volumes[0], volume);
}

// A keep can be moved, the one moved from then keeping nothing
static_assert(std::is_nothrow_move_constructible_v<CUDFKeep> &&
              std::is_nothrow_move_assignable_v<CUDFKeep>);

// A keep mounts nothing itself, so work it guards that reads nothing from the image costs nothing
TEST(TestUDFContext, AKeepMountsNothingItself)
{
  const size_t before{CUDFContext::Mounts()};
  {
    const CUDFKeep keep{Image()};
  }
  EXPECT_EQ(before, CUDFContext::Mounts());
}

// Once something mounts the volume it stays mounted for as long as the keep lives, and goes with it
TEST(TestUDFContext, AVolumeIsKeptMountedOnceMountedForAsLongAsTheKeepLives)
{
  const std::string image{Image()};
  const size_t before{CUDFContext::Mounts()};
  {
    const CUDFKeep keep{image};
    MountAndLetGo(image);
    MountAndLetGo(image);
    EXPECT_EQ(before + 1, CUDFContext::Mounts());
  }
  MountAndLetGo(image);
  EXPECT_EQ(before + 2, CUDFContext::Mounts());
}

// A volume mounted before the keep is made is kept too
TEST(TestUDFContext, AVolumeMountedBeforeTheKeepIsKept)
{
  const std::string image{Image()};
  std::shared_ptr<CUDFContext> held{CUDFContext::Get(image)};
  ASSERT_NE(nullptr, held);
  const size_t before{CUDFContext::Mounts()};
  const CUDFKeep keep{image};
  held.reset();
  MountAndLetGo(image);
  EXPECT_EQ(before, CUDFContext::Mounts());
}

// A volume two keeps guard is let go of with the last of them
TEST(TestUDFContext, AVolumeKeptTwiceIsLetGoOfWithTheLastKeep)
{
  const std::string image{Image()};
  const size_t before{CUDFContext::Mounts()};
  std::optional<CUDFKeep> first{std::in_place, image};
  {
    const CUDFKeep second{image};
    MountAndLetGo(image);
  }
  MountAndLetGo(image);
  EXPECT_EQ(before + 1, CUDFContext::Mounts());

  first.reset();
  MountAndLetGo(image);
  EXPECT_EQ(before + 2, CUDFContext::Mounts());
}

// A keep moved keeps the volume where it was moved to, and one moved over lets go of what it kept
TEST(TestUDFContext, AMovedKeepKeepsTheVolumeWhereItIsMovedTo)
{
  const std::string image{Image()};
  const size_t before{CUDFContext::Mounts()};
  std::optional<CUDFKeep> moved;
  {
    CUDFKeep keep{image};
    MountAndLetGo(image);
    moved.emplace(std::move(keep));
  }
  MountAndLetGo(image);
  EXPECT_EQ(before + 1, CUDFContext::Mounts());

  *moved = CUDFKeep{URIUtils::GetDirectory(image)};
  MountAndLetGo(image);
  EXPECT_EQ(before + 2, CUDFContext::Mounts());
}

// The image is found from a udf:// URL of a file on it and from a disc URL of it, as well as from
// its own path; the path of anything else keeps nothing
TEST(TestUDFContext, AKeepFindsTheImageOfAUdfOrDiscUrl)
{
  const std::string image{Image()};
  CURL udf{"udf://"};
  udf.SetHostName(image);
  udf.SetFileName("BDMV/index.bdmv");
  for (const std::string& path :
       {udf.Get(), URIUtils::GetDiscAllEpisodesPath(image),
        URIUtils::GetDiscTitlePath(URIUtils::GetDiscPath(image, URIUtils::ImageDisc::DVD), 1)})
  {
    const size_t before{CUDFContext::Mounts()};
    {
      const CUDFKeep keep{path};
      MountAndLetGo(image);
      MountAndLetGo(image);
    }
    EXPECT_EQ(before + 1, CUDFContext::Mounts()) << path;
  }

  const size_t before{CUDFContext::Mounts()};
  const CUDFKeep keep{URIUtils::GetDirectory(image)};
  MountAndLetGo(image);
  MountAndLetGo(image);
  EXPECT_EQ(before + 2, CUDFContext::Mounts());
}
