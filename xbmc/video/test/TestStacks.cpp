/*
 *  Copyright (C) 2022 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "application/ApplicationPlayerCallback.h"
#include "application/ApplicationStackHelper.h"
#include "cores/IPlayer.h"
#include "filesystem/Directory.h"
#include "filesystem/StackDirectory.h"
#include "platform/Filesystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/ItemProperties.h"
#include "utils/RegExp.h"
#include "utils/SaveFileStateJob.h"
#include "utils/URIUtils.h"
#include "video/Bookmark.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoUtils.h"

#include <chrono>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;

using ::testing::Test;
using ::testing::ValuesIn;
using ::testing::WithParamInterface;

namespace
{
const std::string VIDEO_EXTENSIONS = ".mpg|.mpeg|.mp4|.mkv|.mk3d|.iso";

int SizeAfterStacking(const std::vector<std::string>& fileNames)
{
  CFileItemList items{R"(D:\Movies\Movie folder\)"};
  for (const auto& name : fileNames)
  {
    const auto item{std::make_shared<CFileItem>(items.GetPath() + name, false)};
    item->SetLabel(name);
    items.Add(item);
  }
  items.Stack();
  return items.Size();
}
} // namespace

class TestStacks : public ::testing::Test
{
protected:
  TestStacks() = default;
  ~TestStacks() override
  {
    // Put back the stack expressions a test may have changed
    m_advancedSettings->m_folderStackRegExps = m_folderStackRegExps;
    m_advancedSettings->m_videoStackRegExps = m_videoStackRegExps;

    if (!m_folder.empty())
      CDirectory::RemoveRecursive(m_folder);
  }

  //! Makes the files named, and the folders they are in, in a new folder of the test's own
  const std::string& MakeFolder(const std::vector<std::string>& files)
  {
    std::error_code ec;
    m_folder = KODI::PLATFORM::FILESYSTEM::create_temp_directory(ec);
    for (const auto& file : files)
    {
      const std::string path{URIUtils::AddFileToFolder(m_folder, file)};
      CUtil::CreateDirectoryEx(URIUtils::GetDirectory(path));
      std::ofstream stream{path};
    }
    return m_folder;
  }

  std::string m_folder;
  const std::shared_ptr<CAdvancedSettings> m_advancedSettings{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const std::vector<CRegExp> m_folderStackRegExps{m_advancedSettings->m_folderStackRegExps};
  const std::vector<CRegExp> m_videoStackRegExps{m_advancedSettings->m_videoStackRegExps};
};

TEST_F(TestStacks, TestMovieFilesStackFilesAB)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_ab/Movie-(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  // make sure items has 2 items (the two movie parts)
  EXPECT_EQ(items.Size(), 2);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);
  // check the single item in the stack is a stack://
  if (!items.IsEmpty())
  {
    EXPECT_EQ(items.Get(0)->IsStack(), true);
  }
}

TEST_F(TestStacks, TestMovieFilesStackFilesPart)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_part/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  // make sure items has 3 items (the three movie parts)
  EXPECT_EQ(items.Size(), 3);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);
  // check the single item in the stack is a stack://
  if (!items.IsEmpty())
  {
    EXPECT_EQ(items.Get(0)->IsStack(), true);
  }
}

TEST_F(TestStacks, TestMovieFilesStackDvdIso)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  // make sure items has 2 items (the two dvd isos)
  EXPECT_EQ(items.Size(), 2);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);
  // check the single item in the stack is a stack://
  if (!items.IsEmpty())
  {
    EXPECT_EQ(items.Get(0)->IsStack(), true);
  }
}

TEST_F(TestStacks, TestStackPartToPlayIsVideo)
{
  // A part without a video tag would be classified by its extension, which a
  // game client may claim (eg. .iso), and then played by RetroPlayer.
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);
  ASSERT_TRUE(items.Get(0)->IsStack());

  CApplicationStackHelper stackHelper;
  ASSERT_TRUE(stackHelper.InitializeStack(*items.Get(0)));

  CFileItem part{*items.Get(0)};
  CPlayerOptions options;
  stackHelper.GetStackPartAndOptions(part, options, true);
  EXPECT_FALSE(part.IsStack());
  EXPECT_TRUE(part.HasVideoInfoTag());
}

TEST_F(TestStacks, TestChosenDiscStackPartWithoutTimes)
{
  // Disc image stack parts have no times until played, so the part number selects the part
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);
  ASSERT_TRUE(items.Get(0)->IsStack());

  CApplicationStackHelper stackHelper;
  ASSERT_TRUE(stackHelper.InitializeStack(*items.Get(0)));
  ASSERT_EQ(stackHelper.GetKnownStackParts(), 0);

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(items.Get(0)->GetDynPath(), paths);
  ASSERT_EQ(paths.size(), 2);

  CFileItem part{*items.Get(0)};
  part.SetStartPartNumber(2);
  part.SetStartOffset(0);
  CPlayerOptions options;
  stackHelper.GetStackPartAndOptions(part, options, false);
  EXPECT_EQ(stackHelper.GetCurrentPartNumber(), 1);
  EXPECT_EQ(part.GetPath(), paths[1]);
  EXPECT_EQ(options.starttime, 0.0);
}

TEST_F(TestStacks, TestResolvedDiscStackPartKeepsItsPath)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);

  CApplicationStackHelper stackHelper;
  ASSERT_TRUE(stackHelper.InitializeStack(*items.Get(0)));

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(items.Get(0)->GetDynPath(), paths);
  ASSERT_EQ(paths.size(), 2);

  const std::string playlist{"bluray://part1/BDMV/PLAYLIST/00800.mpls"};
  CFileItem part{paths[0], false};
  part.SetDynPath(playlist);
  stackHelper.SetStackPartPath(part);

  const CFileItem& stackPart{stackHelper.SetStackPartAsCurrent(0)};
  EXPECT_EQ(stackPart.GetPath(), paths[0]);
  EXPECT_EQ(stackPart.GetDynPath(), playlist);
}

TEST_F(TestStacks, TestDiscStackPartLeftBySeekKeepsItsPosition)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);

  const auto stackHelper{std::make_shared<CApplicationStackHelper>()};
  ASSERT_TRUE(stackHelper->InitializeStack(*items.Get(0)));

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(items.Get(0)->GetDynPath(), paths);
  ASSERT_EQ(paths.size(), 2);
  const CFileItem part1{paths[0], false};
  const CFileItem part2{paths[1], false};

  // Both parts played in order, 600s each
  stackHelper->IncreaseKnownStackParts();
  stackHelper->IncreaseKnownStackParts();
  stackHelper->SetStackPartStartTime(part2, 600s);
  stackHelper->SetStackTotalTime(1200s);

  // The part sought to is already current when the part left is closed
  stackHelper->SetSeekingParts(true);
  CBookmark bookmark;

  // Seek back from the last part
  stackHelper->SetStackPartAsCurrent(0);
  bookmark.timeInSeconds = 300.0;
  bookmark.totalTimeInSeconds = 600.0;
  EXPECT_TRUE(KODI::APPLICATION::UpdateDiscStackBookmark(bookmark, part2, stackHelper));
  EXPECT_FALSE(KODI::VIDEO::UTILS::GetNextPartFromBookmark(bookmark));
  EXPECT_EQ(bookmark.timeInSeconds, 900.0);
  EXPECT_EQ(bookmark.totalTimeInSeconds, 1200.0);

  // Seek into the last part from near the end of the first
  stackHelper->SetStackPartAsCurrent(1);
  bookmark.Reset();
  bookmark.timeInSeconds = 590.0;
  bookmark.totalTimeInSeconds = 600.0;
  EXPECT_TRUE(KODI::APPLICATION::UpdateDiscStackBookmark(bookmark, part1, stackHelper));
  EXPECT_EQ(bookmark.timeInSeconds, 590.0);
  EXPECT_EQ(bookmark.totalTimeInSeconds, 1200.0);

  // A DVD's title says that it was stopped. That is neither near the end of the stack, nor barely
  // begun after a seek back into the first part.
  for (const auto& [part, current, time, expected] :
       {std::tuple{part1, 1, 590.0, 590.0}, std::tuple{part2, 0, 60.0, 660.0}})
  {
    SCOPED_TRACE(current);
    CFileItem title{part};
    title.SetProperty(KODI::ITEM::PROPERTY::STOPPED_BEFORE_END, true);
    stackHelper->SetStackPartAsCurrent(current);
    bookmark.Reset();
    bookmark.timeInSeconds = time;
    bookmark.totalTimeInSeconds = 600.0;
    EXPECT_TRUE(KODI::APPLICATION::UpdateDiscStackBookmark(bookmark, title, stackHelper));
    EXPECT_EQ(bookmark.timeInSeconds, expected);
    EXPECT_EQ(bookmark.totalTimeInSeconds, 1200.0);
  }

  // Without a seek, the end of the last part finishes the stack
  stackHelper->SetStackPartAsCurrent(1);
  stackHelper->SetSeekingParts(false);
  bookmark.Reset();
  bookmark.timeInSeconds = 599.0;
  bookmark.totalTimeInSeconds = 600.0;
  EXPECT_TRUE(KODI::APPLICATION::UpdateDiscStackBookmark(bookmark, part2, stackHelper));
  EXPECT_EQ(bookmark.timeInSeconds, -1.0);
}

// The time of a Blu-ray's playlist that finished is past any end
TEST_F(TestStacks, TestFinishedPartOnlyFinishesTheStackIfItIsTheLast)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);

  const auto stackHelper{std::make_shared<CApplicationStackHelper>()};
  ASSERT_TRUE(stackHelper->InitializeStack(*items.Get(0)));

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(items.Get(0)->GetDynPath(), paths);
  ASSERT_EQ(paths.size(), 2);
  const CFileItem part1{paths[0], false};
  const CFileItem part2{paths[1], false};
  stackHelper->SetStackPartStartTime(part2, 600s);
  stackHelper->SetStackTotalTime(1200s);

  CBookmark bookmark;
  bookmark.timeInSeconds = bookmark.totalTimeInSeconds = std::numeric_limits<double>::max() / 1000;
  KODI::APPLICATION::UpdateTimedStackBookmark(bookmark, part1, stackHelper);
  EXPECT_TRUE(stackHelper->IsCurrentPartFinished());
  EXPECT_EQ(bookmark.timeInSeconds, 600.0);
  EXPECT_EQ(bookmark.totalTimeInSeconds, 1200.0);

  bookmark.timeInSeconds = bookmark.totalTimeInSeconds = std::numeric_limits<double>::max() / 1000;
  KODI::APPLICATION::UpdateTimedStackBookmark(bookmark, part2, stackHelper);
  EXPECT_TRUE(stackHelper->IsCurrentPartFinished());
  EXPECT_GE(bookmark.timeInSeconds, 1200.0);

  // A part that was stopped keeps its place in the stack
  bookmark.timeInSeconds = 300.0;
  bookmark.totalTimeInSeconds = 600.0;
  KODI::APPLICATION::UpdateTimedStackBookmark(bookmark, part2, stackHelper);
  EXPECT_FALSE(stackHelper->IsCurrentPartFinished());
  EXPECT_EQ(bookmark.timeInSeconds, 900.0);
}

TEST_F(TestStacks, TestPartlyTimedDiscStack)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);

  const auto stackHelper{std::make_shared<CApplicationStackHelper>()};
  ASSERT_TRUE(stackHelper->InitializeStack(*items.Get(0)));

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(items.Get(0)->GetDynPath(), paths);
  ASSERT_EQ(paths.size(), 2);
  const CFileItem part1{paths[0], false};

  // Only the first part played, so the stack total time ends with it
  stackHelper->IncreaseKnownStackParts();
  stackHelper->SetStackTotalTime(600s);
  EXPECT_TRUE(KODI::APPLICATION::IsPartlyTimedDiscStack(part1, stackHelper));

  stackHelper->IncreaseKnownStackParts();
  stackHelper->SetStackTotalTime(1200s);
  EXPECT_FALSE(KODI::APPLICATION::IsPartlyTimedDiscStack(part1, stackHelper));

  // Not part of the stack
  EXPECT_FALSE(KODI::APPLICATION::IsPartlyTimedDiscStack(
      CFileItem{movieFolder + "/other.iso", false}, stackHelper));
}

TEST_F(TestStacks, TestResolvedDiscStackPartKeepsTheStackIdentity)
{
  // An add-on's disc stack is known by the add-on's url, whatever its parts resolve to
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  items.Stack();
  ASSERT_EQ(items.Size(), 1);

  const std::string addonUrl{"plugin://plugin.video.test/?movie=1"};
  CFileItem stack{addonUrl, false};
  stack.SetDynPath(items.Get(0)->GetDynPath());

  CApplicationStackHelper stackHelper;
  ASSERT_TRUE(stackHelper.InitializeStack(stack));

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(stack.GetDynPath(), paths);
  ASSERT_EQ(paths.size(), 2);

  const std::string playlist{"bluray://part1/BDMV/PLAYLIST/00800.mpls"};
  CFileItem part{paths[0], false};
  part.SetDynPath(playlist);
  stackHelper.SetStackPartPath(part);

  const auto aggregate{stackHelper.GetStack(CFileItem{playlist, false})};
  ASSERT_NE(aggregate, nullptr);
  EXPECT_EQ(aggregate->GetPath(), addonUrl);
  EXPECT_EQ(CSaveFileState::ProgressTrackingFileOf(*aggregate), addonUrl);
}

TEST_F(TestStacks, TestMovieFilesStackBlurayIso)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, VIDEO_EXTENSIONS, DIR_FLAG_DEFAULTS);
  // make sure items has 2 items (the two bluray isos)
  EXPECT_EQ(items.Size(), 2);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);
  // check the single item in the stack is a stack://
  if (!items.IsEmpty())
  {
    EXPECT_EQ(items.Get(0)->IsStack(), true);
  }
}

TEST_F(TestStacks, TestMovieFilesStackFolderFilesPart)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_subfolder_parts/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, "", DIR_FLAG_DEFAULTS);
  // make sure items has 3 items (the three movie parts)
  EXPECT_EQ(items.Size(), 3);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);
  // check the single item in the stack is a stack://
  if (!items.IsEmpty())
  {
    EXPECT_EQ(items.Get(0)->IsStack(), true);
    EXPECT_EQ(items.Get(0)->IsFolder(), false);
  }
}

TEST_F(TestStacks, TestFilesOnlyStackWhenOnlyTheirVolumeDiffers)
{
  // Parts of a stack differ only in their volume, so a file whose name matches a stack
  // expression must not stack with one whose name differs elsewhere as well

  // a movie and its trailer both yield the title 'it cha' and the volume 'pte'
  EXPECT_EQ(SizeAfterStacking({"It Chapter Two (2019).mp4", "It Chapter Two (2019)-trailer.mp4"}),
            2);

  // three unrelated films all yield the title 'ca' and the volume 'pta'
  EXPECT_EQ(SizeAfterStacking({"Captain America - The First Avenger (2011).mp4",
                               "Captain Phillips (2013).mp4",
                               "Captain America - The Winter Soldier (2014).mp4"}),
            3);

  // sequels are not parts of one another
  EXPECT_EQ(
      SizeAfterStacking({"John Wick - Chapter 2 (2017).mp4", "John Wick - Chapter 4 (2023).mp4"}),
      2);

  // real parts still stack, whatever else the name carries..
  EXPECT_EQ(SizeAfterStacking({"Movie (2001) part1 [1080p].mkv", "Movie (2001) part2 [1080p].mkv"}),
            1);

  // ..including parts that are not in the same container
  EXPECT_EQ(SizeAfterStacking({"Movie (2001) cd1.avi", "Movie (2001) cd2.mkv"}), 1);

  // but the same part in two containers is two versions of that part, not a stack
  EXPECT_EQ(SizeAfterStacking({"Movie (2001) cd1.avi", "Movie (2001) cd1.mkv"}), 2);
}

TEST_F(TestStacks, TestFolderStacksIgnoreAnyFurtherCapturesOfTheirExpression)
{
  // A custom <folderstacking> expression may capture more than the title and the volume
  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const auto folderStackRegExps{advancedSettings->m_folderStackRegExps};

  CRegExp regExp{true, CRegExp::autoUtf8};
  EXPECT_TRUE(regExp.RegComp("()((?:p(?:(?:ar)?t)[ _.-]*([0-9])))$"));
  advancedSettings->m_folderStackRegExps = {regExp};

  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_subfolder_parts/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, "", DIR_FLAG_DEFAULTS);
  EXPECT_EQ(items.Size(), 3);

  items.Stack();
  EXPECT_EQ(items.Size(), 1);

  advancedSettings->m_folderStackRegExps = folderStackRegExps;
}

TEST_F(TestStacks, TestOneVolumeWithOtherSeparatorsIsNotAnotherPart)
{
  // "cd1" and "-cd1" are the same part twice, so the files are not a stack of three parts
  EXPECT_EQ(SizeAfterStacking({"Movie cd1.mkv", "Movie-cd1.mkv", "Movie cd2.mkv"}), 3);
}

TEST_F(TestStacks, TestFilesStackWithoutFolderExpressions)
{
  // An empty <folderstacking> stops folder stacking, not file stacking
  m_advancedSettings->m_folderStackRegExps.clear();

  EXPECT_EQ(SizeAfterStacking({"Movie part1.mkv", "Movie part2.mkv"}), 1);
}

TEST_F(TestStacks, TestFoldersStackWithoutFileExpressions)
{
  // An empty <moviestacking> stops file stacking, not folder stacking
  m_advancedSettings->m_videoStackRegExps.clear();

  const std::string movieFolder{
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_subfolder_parts/Movie_(2001)")};
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, "", DIR_FLAG_DEFAULTS);
  ASSERT_EQ(items.Size(), 3);

  items.Stack();
  ASSERT_EQ(items.Size(), 1);
  EXPECT_TRUE(items.Get(0)->IsStack());
}

TEST_F(TestStacks, TestFolderStackPartIsItsFileNotASubfolder)
{
  // A part's folder may hold a folder as well as its video, here one that is listed first where
  // a listing is sorted
  const std::string folder{
      MakeFolder({"Movie CD1/Subs/Video.srt", "Movie CD1/Video.mkv", "Movie CD2/Video.mkv"})};
  CFileItemList items;
  CDirectory::GetDirectory(folder, items, "", DIR_FLAG_DEFAULTS);
  ASSERT_EQ(items.Size(), 2);

  items.Stack();
  ASSERT_EQ(items.Size(), 1);

  std::vector<std::string> paths;
  CStackDirectory::GetPaths(items.Get(0)->GetPath(), paths);
  EXPECT_EQ(paths,
            (std::vector<std::string>{URIUtils::AddFileToFolder(folder, "Movie CD1/Video.mkv"),
                                      URIUtils::AddFileToFolder(folder, "Movie CD2/Video.mkv")}));
}

TEST_F(TestStacks, TestLoneFolderStackPartStaysAFolder)
{
  // A folder that looks like a part of a folder stack but has no other part to stack with must
  // stay a folder, so that it is still listed and scanned as a movie folder of its own
  const std::string movieFolder{
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_subfolder_parts/Movie_(2001)")};
  CFileItemList items{movieFolder};

  const auto part{
      std::make_shared<CFileItem>(URIUtils::AddFileToFolder(movieFolder, "part_1"), true)};
  part->SetLabel("part_1");
  items.Add(part);

  // an unrelated movie, so that the list is not a single item
  items.Add(std::make_shared<CFileItem>(
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_ab/Movie-(2001)/Movie-(2001)A.mp4"),
      false));

  items.Stack();

  EXPECT_EQ(items.Size(), 2);
  EXPECT_EQ(part->IsFolder(), true);
  EXPECT_EQ(part->IsStack(), false);
}

TEST_F(TestStacks, TestMovieFilesStackFolderFilesPart2)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_subfolder_movie");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, "", DIR_FLAG_DEFAULTS);
  // make sure items has 2 items (the two movie parts)
  EXPECT_EQ(items.Size(), 2);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);
  // check the single item in the stack is a stack://
  if (!items.IsEmpty())
  {
    EXPECT_EQ(items.Get(0)->IsStack(), true);
    EXPECT_EQ(items.Get(0)->IsFolder(), false);
  }
}

#ifdef HAVE_LIBBLURAY
// The Blu-ray part is only recognised as a disc folder when libbluray is available.
TEST_F(TestStacks, TestMovieFilesStackFolderFilesDiscPart)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_subfolder_disc_parts/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, "", DIR_FLAG_DEFAULTS);
  // make sure items has 2 items (the two movie parts)
  EXPECT_EQ(items.Size(), 2);
  // stack the items and make sure we end up with a single movie
  items.Stack();
  EXPECT_EQ(items.Size(), 1);

  // check the single item in the stack is a stack://
  std::shared_ptr<CFileItem> item{items.Get(0)};
  EXPECT_EQ(item->IsStack(), true);
  EXPECT_EQ(item->IsFolder(), false);

  // check bluray/dvd paths
  std::vector<std::string> paths;
  CStackDirectory::GetPaths(item->GetPath(), paths);
  EXPECT_EQ(paths.size(), 2);
  if (paths.size() == 2)
  {
    EXPECT_EQ(URIUtils::IsDVDFile(paths[0]), true);
    EXPECT_EQ(URIUtils::IsBDFile(paths[1]), true);
  }
}
#endif

TEST_F(TestStacks, TestStackIsNotItselfADiscFile)
{
  // stack://<part1> , <part2>\BDMV\index.bdmv should not be taken for a plain Blu-ray file, which can make
  // GetParentPath() truncate the url mid-stack and ultimately produced a bluray:// url rooted at the folder
  // of the last part.
  const std::string bdStack{
      R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie_PART2\BDMV\index.bdmv)"};
  const std::string dvdStack{
      R"(stack://D:\Movies\Movie_PART1\VIDEO_TS\VIDEO_TS.IFO , D:\Movies\Movie_PART2\VIDEO_TS\VIDEO_TS.IFO)"};

  EXPECT_FALSE(URIUtils::IsBDFile(bdStack));
  EXPECT_FALSE(URIUtils::IsDVDFile(dvdStack));
  EXPECT_FALSE(URIUtils::IsOpticalMediaFile(bdStack));
  EXPECT_FALSE(URIUtils::IsOpticalMediaFile(dvdStack));

  // CURL keeps the whole remainder of a stack:// url in its filename, so it must agree
  EXPECT_FALSE(CURL(bdStack).IsBDFile());
  EXPECT_FALSE(CURL(dvdStack).IsDVDFile());
  EXPECT_FALSE(CURL(bdStack).IsOpticalMediaFile());

  // KODI::VIDEO::IsDVDFile() does not delegate to URIUtils, so it needs its own guard - without
  // it a DVD folder stack takes the disc branch in eg. CFileItem::GetLocalMetadataPath and
  // CGUIDialogVideoInfo::DeleteVideoItemFromDatabase, which then act on the folder of the parts
  EXPECT_FALSE(KODI::VIDEO::IsDVDFile(CFileItem(dvdStack, false)));

  // ..but the individual members still are disc files
  std::vector<std::string> paths;
  CStackDirectory::GetPaths(bdStack, paths);
  ASSERT_EQ(paths.size(), 2U);
  EXPECT_TRUE(URIUtils::IsBDFile(paths[0]));
  EXPECT_TRUE(URIUtils::IsBDFile(paths[1]));

  CStackDirectory::GetPaths(dvdStack, paths);
  ASSERT_EQ(paths.size(), 2U);
  EXPECT_TRUE(KODI::VIDEO::IsDVDFile(CFileItem(paths[0], false)));
  EXPECT_TRUE(KODI::VIDEO::IsDVDFile(CFileItem(paths[1], false)));

  // The stack is unwrapped intact (not truncated at the last separator of the whole url)
  EXPECT_EQ(URIUtils::GetParentPath(bdStack), R"(D:\Movies\)");
}

TEST_F(TestStacks, TestStackIsNotItselfADiscImage)
{
  // A stack of .ISOs must not be classified from its tail either - otherwise it takes the disc
  // branch in eg. CVideoDatabase::GetMovieId/GetVideoVersionsByPath, which asks for a bluray://
  // playlist path that a container cannot have. Use IsDiscImageStack() to spot these instead
  const std::string isoStack{R"(stack://D:\Movies\Movie.CD1.iso , D:\Movies\Movie.CD2.iso)"};

  EXPECT_FALSE(URIUtils::IsDiscImage(isoStack));
  EXPECT_FALSE(CURL(isoStack).IsDiscImage());
  EXPECT_FALSE(CFileItem(isoStack, false).IsDiscImage());

  // The stack as a whole is still recognised as one holding disc parts..
  EXPECT_TRUE(URIUtils::IsDiscImageStack(isoStack));

  // ..and the individual members are still disc images
  std::vector<std::string> paths;
  CStackDirectory::GetPaths(isoStack, paths);
  ASSERT_EQ(paths.size(), 2U);
  EXPECT_TRUE(URIUtils::IsDiscImage(paths[0]));
  EXPECT_TRUE(URIUtils::IsDiscImage(paths[1]));

  // A single .ISO is unaffected
  EXPECT_TRUE(URIUtils::IsDiscImage(R"(D:\Movies\Movie.iso)"));
  EXPECT_TRUE(CURL(R"(D:\Movies\Movie.iso)").IsDiscImage());
}

TEST_F(TestStacks, TestStackHasDiscPart)
{
  // Any stack holding a disc can be held in the library under a path that differs from the one
  // listed, as the playlist of each disc is only known once the discs have been scanned. Which
  // form each part happens to take says nothing about that - a disc image, in particular, names
  // itself in both forms
  EXPECT_TRUE(CStackDirectory::HasDiscPart(
      R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie_PART2\BDMV\index.bdmv)"));
  EXPECT_TRUE(
      CStackDirectory::HasDiscPart(R"(stack://D:\Movies\Movie.CD1.iso , D:\Movies\Movie.CD2.iso)"));
  EXPECT_TRUE(CStackDirectory::HasDiscPart(
      R"(stack://D:\Movies\Movie_PART1\VIDEO_TS\VIDEO_TS.IFO , D:\Movies\Movie_PART2\VIDEO_TS\VIDEO_TS.IFO)"));
  EXPECT_TRUE(CStackDirectory::HasDiscPart(
      R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
      R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00801.mpls)"));

  // a mixed stack still holds a disc
  EXPECT_TRUE(CStackDirectory::HasDiscPart(
      R"(stack://D:\Movies\Movie_PART1\VIDEO_TS\VIDEO_TS.IFO , D:\Movies\Movie.CD2.iso)"));
  EXPECT_TRUE(
      CStackDirectory::HasDiscPart(R"(stack://D:\Movies\Movie.CD1.mkv , D:\Movies\Movie.CD2.iso)"));

  // A stack of ordinary files holds none, and is stored as it is listed
  EXPECT_FALSE(
      CStackDirectory::HasDiscPart(R"(stack://D:\Movies\Movie.CD1.mkv , D:\Movies\Movie.CD2.mkv)"));
  EXPECT_FALSE(CStackDirectory::HasDiscPart(
      R"(stack://D:\Movies\Movie.part1.mp4 , D:\Movies\Movie.part2.mp4)"));

  // Anything that is not a stack is answered for rather than unwrapped
  EXPECT_FALSE(CStackDirectory::HasDiscPart(R"(D:\Movies\Movie_PART1\BDMV\index.bdmv)"));
  EXPECT_FALSE(CStackDirectory::HasDiscPart("D:\\a.iso"));
  EXPECT_FALSE(CStackDirectory::HasDiscPart(""));
}

TEST_F(TestStacks, TestStackBasePathIsIndependentOfPlaylistResolution)
{
  // A stack of discs is looked up among the rows stored under its base path (see
  // CVideoDatabase::GetDiscStackFileId), so both forms of one have to reduce to the same base
  // path or a stack already in the library is not found and is scraped again
  EXPECT_EQ(
      CStackDirectory::GetBasePath(
          R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie_PART2\BDMV\index.bdmv)"),
      CStackDirectory::GetBasePath(
          R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
          R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00801.mpls)"));

  // ..a stack of disc images, which resolves through udf://
  EXPECT_EQ(
      CStackDirectory::GetBasePath(R"(stack://D:\Movies\Movie.CD1.iso , D:\Movies\Movie.CD2.iso)"),
      CStackDirectory::GetBasePath(
          R"(stack://bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD1.iso%2f/BDMV/PLAYLIST/01003.mpls , )"
          R"(bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD2.iso%2f/BDMV/PLAYLIST/01003.mpls)"));

  // ..a rip held in the movie folder itself rather than a folder per part
  EXPECT_EQ(CStackDirectory::GetBasePath(
                R"(stack://D:\Movies\Movie\BDMV\index.bdmv , D:\Movies\Movie2\BDMV\index.bdmv)"),
            CStackDirectory::GetBasePath(
                R"(stack://bluray://D%3a%5cMovies%5cMovie%5c/BDMV/PLAYLIST/00800.mpls , )"
                R"(bluray://D%3a%5cMovies%5cMovie2%5c/BDMV/PLAYLIST/00800.mpls)"));

  // ..and a stack whose parts are not all held the same way
  EXPECT_EQ(
      CStackDirectory::GetBasePath(
          R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie.CD2.iso)"),
      CStackDirectory::GetBasePath(
          R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
          R"(bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD2.iso%2f/BDMV/PLAYLIST/01003.mpls)"));
}

TEST_F(TestStacks, TestRelativePartPlaylists)
{
  // On import the parts are resolved against the nfo's folder, ie. the stack's base path, and have
  // to give back the paths that stacking finds
  const auto check = [](const std::string& stackPath, const std::string& base,
                        const std::vector<StackPartPlaylist>& expected,
                        const std::vector<std::string>& resolved)
  {
    const std::vector<StackPartPlaylist> parts{
        CStackDirectory::GetRelativePartPlaylists(stackPath)};
    ASSERT_EQ(parts.size(), expected.size()) << stackPath;
    EXPECT_EQ(CStackDirectory::GetBasePath(stackPath), base);
    for (size_t i{0}; i < parts.size(); ++i)
    {
      EXPECT_EQ(parts[i].file, expected[i].file);
      EXPECT_EQ(parts[i].playlist, expected[i].playlist);
      EXPECT_EQ(URIUtils::AddFileToFolder(base, parts[i].file), resolved[i]);
    }
  };

  // Folder stack of disc images
  check(
      R"(stack://bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie_PART1%255cmovie.iso%2f/BDMV/PLAYLIST/01003.mpls , )"
      R"(bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie_PART2%255cmovie.iso%2f/BDMV/PLAYLIST/01004.mpls)",
      R"(D:\Movies\)", {{"Movie_PART1/movie.iso", 1003}, {"Movie_PART2/movie.iso", 1004}},
      {R"(D:\Movies\Movie_PART1\movie.iso)", R"(D:\Movies\Movie_PART2\movie.iso)"});

  // Folder stack of BDMV folders
  check(R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
        R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00801.mpls)",
        R"(D:\Movies\)",
        {{"Movie_PART1/BDMV/index.bdmv", 800}, {"Movie_PART2/BDMV/index.bdmv", 801}},
        {R"(D:\Movies\Movie_PART1\BDMV\index.bdmv)", R"(D:\Movies\Movie_PART2\BDMV\index.bdmv)"});

  // Only the parts with a playlist are recorded
  check(R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
        R"(D:\Movies\Movie_PART2\movie.mkv)",
        R"(D:\Movies\)", {{"Movie_PART1/BDMV/index.bdmv", 800}},
        {R"(D:\Movies\Movie_PART1\BDMV\index.bdmv)"});

  // File stack of disc images on a network share
  check(
      "stack://bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie.cd1.iso%2f/BDMV/"
      "PLAYLIST/00800.mpls , bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie.cd2.iso%2f/"
      "BDMV/PLAYLIST/00800.mpls",
      "smb://somepath/", {{"movie.cd1.iso", 800}, {"movie.cd2.iso", 800}},
      {"smb://somepath/movie.cd1.iso", "smb://somepath/movie.cd2.iso"});

  // An unresolved stack has nothing to record
  check(R"(stack://D:\Movies\Movie_PART1\movie.iso , D:\Movies\Movie_PART2\movie.iso)",
        R"(D:\Movies\)", {}, {});
}

TEST_F(TestStacks, TestSameDiscStack)
{
  const std::string bdStack{
      R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie_PART2\BDMV\index.bdmv)"};
  const std::string resolvedBdStack{
      R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
      R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00801.mpls)"};

  // A stack listed from disc names no playlist, so it matches the resolved form of itself in the
  // library - the point of the comparison
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(bdStack, resolvedBdStack));
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(resolvedBdStack, bdStack));
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(bdStack, bdStack));
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(resolvedBdStack, resolvedBdStack));

  // ..but a disc can hold a cut, or a feature, per playlist, so two resolved stacks of the same
  // discs that name different playlists are different movies
  const std::string otherPlaylists{
      R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00900.mpls , )"
      R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00901.mpls)"};
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(resolvedBdStack, otherPlaylists));

  // one differing part is enough
  const std::string onePlaylistDiffers{
      R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
      R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00901.mpls)"};
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(resolvedBdStack, onePlaylistDiffers));

  // Different discs, and a different number of them, never match
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(
      bdStack,
      R"(stack://D:\Movies\Other_PART1\BDMV\index.bdmv , D:\Movies\Other_PART2\BDMV\index.bdmv)"));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(
      bdStack, R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , )"
               R"(D:\Movies\Movie_PART2\BDMV\index.bdmv , D:\Movies\Movie_PART3\BDMV\index.bdmv)"));

  // ..nor do the same discs in a different order
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(
      bdStack,
      R"(stack://D:\Movies\Movie_PART2\BDMV\index.bdmv , D:\Movies\Movie_PART1\BDMV\index.bdmv)"));

  // A stack of disc images behaves the same way through udf://
  const std::string isoStack{R"(stack://D:\Movies\Movie.CD1.iso , D:\Movies\Movie.CD2.iso)"};
  const std::string resolvedIsoStack{
      R"(stack://bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD1.iso%2f/BDMV/PLAYLIST/01003.mpls , )"
      R"(bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD2.iso%2f/BDMV/PLAYLIST/01003.mpls)"};
  const std::string resolvedIsoStackOtherPlaylist{
      R"(stack://bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD1.iso%2f/BDMV/PLAYLIST/01050.mpls , )"
      R"(bluray://udf%3a%2f%2fD%253a%255cMovies%255cMovie.CD2.iso%2f/BDMV/PLAYLIST/01050.mpls)"};
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(isoStack, resolvedIsoStack));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(resolvedIsoStack, resolvedIsoStackOtherPlaylist));

  // ..and so do DVDs, which name a title
  const std::string dvdStack{
      R"(stack://D:\Movies\Movie_PART1\VIDEO_TS\VIDEO_TS.IFO , D:\Movies\Movie_PART2\VIDEO_TS\VIDEO_TS.IFO)"};
  const std::string resolvedDvdStack{R"(stack://dvd://D%3a%5cMovies%5cMovie_PART1%5c/title/01 , )"
                                     R"(dvd://D%3a%5cMovies%5cMovie_PART2%5c/title/01)"};
  const std::string oneTitleDiffers{R"(stack://dvd://D%3a%5cMovies%5cMovie_PART1%5c/title/01 , )"
                                    R"(dvd://D%3a%5cMovies%5cMovie_PART2%5c/title/02)"};
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(dvdStack, resolvedDvdStack));
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(dvdStack, oneTitleDiffers));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(resolvedDvdStack, oneTitleDiffers));

  // A stack of plain files is compared as it is listed, and is not a stack of these discs
  const std::string fileStack{R"(stack://D:\Movies\Movie.CD1.mkv , D:\Movies\Movie.CD2.mkv)"};
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(fileStack, fileStack));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(fileStack, isoStack));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(
      fileStack, R"(stack://D:\Movies\Movie.CD1.mkv , D:\Movies\Movie.CD3.mkv)"));

  // Neither side is unwrapped unless it is a stack
  EXPECT_FALSE(
      CStackDirectory::IsSameDiscStack(bdStack, R"(D:\Movies\Movie_PART1\BDMV\index.bdmv)"));
  EXPECT_FALSE(
      CStackDirectory::IsSameDiscStack(R"(D:\Movies\Movie_PART1\BDMV\index.bdmv)", bdStack));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack("D:\\a.iso", "D:\\a.iso"));
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack("", ""));
}

TEST_F(TestStacks, TestSameDiscStackIgnoresSourceOptions)
{
  // The options of a url are no part of the disc a part is held on, nor of the playlist, so a
  // stack has to keep matching the one in the library when they change
  const std::string stack{
      R"(stack://bluray://smb%3a%2f%2fhost%2fshare%2fMovie_PART1%2f/BDMV/PLAYLIST/00800.mpls , )"
      R"(bluray://smb%3a%2f%2fhost%2fshare%2fMovie_PART2%2f/BDMV/PLAYLIST/00800.mpls)"};
  const std::string withOptions{
      R"(stack://bluray://smb%3a%2f%2fhost%2fshare%2fMovie_PART1%2f/BDMV/PLAYLIST/00800.mpls?opt=1 , )"
      R"(bluray://smb%3a%2f%2fhost%2fshare%2fMovie_PART2%2f/BDMV/PLAYLIST/00800.mpls?opt=1)"};

  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(stack, withOptions));
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(withOptions, stack));

  // ..while a different playlist of those same discs is still a different movie
  const std::string otherPlaylist{
      R"(stack://bluray://smb%3a%2f%2fhost%2fshare%2fMovie_PART1%2f/BDMV/PLAYLIST/00900.mpls?opt=1 , )"
      R"(bluray://smb%3a%2f%2fhost%2fshare%2fMovie_PART2%2f/BDMV/PLAYLIST/00900.mpls?opt=1)"};
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(stack, otherPlaylist));

  // A trailing slash on a disc root says nothing about the disc either
  EXPECT_TRUE(CStackDirectory::IsSameDiscStack(
      R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie_PART2\BDMV\index.bdmv)",
      R"(stack://bluray://D%3a%5cMovies%5cMovie_PART1%5c/BDMV/PLAYLIST/00800.mpls , )"
      R"(bluray://D%3a%5cMovies%5cMovie_PART2%5c/BDMV/PLAYLIST/00800.mpls)"));

  // A part that is an ordinary file is compared as one, so two files in a folder stay apart
  EXPECT_FALSE(CStackDirectory::IsSameDiscStack(
      R"(stack://smb://host/share/Movie.CD1.mkv , smb://host/share/Movie.CD2.mkv)",
      R"(stack://smb://host/share/Movie.CD1.mkv , smb://host/share/Movie.CD3.mkv)"));
}

TEST_F(TestStacks, TestStackHasNoBlurayPath)
{
  // Each member of a stack of disc folders is its own disc, so there is no single disc root to
  // put in a bluray:// url.
  const std::string bdStack{
      R"(stack://D:\Movies\Movie_PART1\BDMV\index.bdmv , D:\Movies\Movie_PART2\BDMV\index.bdmv)"};

  EXPECT_TRUE(URIUtils::GetDiscMainTitlePath(bdStack).empty());
  EXPECT_TRUE(URIUtils::GetBlurayPlaylistPath(bdStack).empty());
  EXPECT_TRUE(URIUtils::GetBlurayPlaylistPath(bdStack, 800).empty());
  EXPECT_TRUE(URIUtils::GetDiscTitlesPath(bdStack).empty());
  EXPECT_TRUE(URIUtils::GetDiscEpisodePath(bdStack, 1, 2).empty());
  EXPECT_TRUE(URIUtils::GetDiscAllEpisodesPath(bdStack).empty());
  EXPECT_TRUE(URIUtils::GetDiscMenuPath(bdStack).empty());

  // A single disc folder is unaffected
  EXPECT_EQ(URIUtils::GetDiscMainTitlePath(R"(D:\Movies\Movie_PART1\BDMV\index.bdmv)"),
            R"(bluray://D%3a%5cMovies%5cMovie_PART1%5c/root/main)");
}

TEST_F(TestStacks, TestMovieFilesStackFolderFilesDiscNPart)
{
  const std::string movieFolder =
      XBMC_REF_FILE_PATH("xbmc/video/test/testdata/moviestack_discn_parts/Movie_(2001)");
  CFileItemList items;
  CDirectory::GetDirectory(movieFolder, items, "", DIR_FLAG_DEFAULTS);
  // make sure items has 2 items (the two movie parts)
  EXPECT_EQ(items.Size(), 2);
  // attempt to stack -> should fail as parts are 'Disc n'
  items.Stack();
  EXPECT_EQ(items.Size(), 2);
}

TEST_F(TestStacks, TestConstructStackPath)
{
  CFileItemList items;

  // File stack

  items.Add(std::make_shared<CFileItem>("smb://somepath/movie_part_1.mkv", false));
  items.Add(std::make_shared<CFileItem>("smb://somepath/movie_part_2.mkv", false));

  std::vector<int> index(2);
  index[0] = 0;
  index[1] = 1;

  std::string path{CStackDirectory::ConstructStackPath(items, index)};
  EXPECT_EQ(path, "stack://smb://somepath/movie_part_1.mkv , smb://somepath/movie_part_2.mkv");

  index[0] = 1;
  index[1] = 0;

  path = CStackDirectory::ConstructStackPath(items, index);
  EXPECT_EQ(path, "stack://smb://somepath/movie_part_2.mkv , smb://somepath/movie_part_1.mkv");

  std::vector<std::string> paths;
  paths.emplace_back("smb://somepath/movie_part_1.mkv");
  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path), false);

  paths.emplace_back("smb://somepath/movie_part_2.mkv");
  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path), true);
  EXPECT_EQ(path, "stack://smb://somepath/movie_part_1.mkv , smb://somepath/movie_part_2.mkv");

  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path, "smb://somepath/movie_part_3.mkv"),
            true);
  EXPECT_EQ(path, "stack://smb://somepath/movie_part_1.mkv , smb://somepath/movie_part_2.mkv , "
                  "smb://somepath/movie_part_3.mkv");

  // Folder stack

  items.Clear();

  items.Add(std::make_shared<CFileItem>("smb://somepath/movie/movie_part_1/file.mkv", false));
  items.Add(std::make_shared<CFileItem>("smb://somepath/movie/movie_part_2/file.mkv", false));

  index[0] = 0;
  index[1] = 1;

  path = CStackDirectory::ConstructStackPath(items, index);
  EXPECT_EQ(path, "stack://smb://somepath/movie/movie_part_1/file.mkv , "
                  "smb://somepath/movie/movie_part_2/file.mkv");

  index[0] = 1;
  index[1] = 0;

  path = CStackDirectory::ConstructStackPath(items, index);
  EXPECT_EQ(path, "stack://smb://somepath/movie/movie_part_2/file.mkv , "
                  "smb://somepath/movie/movie_part_1/file.mkv");

  paths.clear();
  paths.emplace_back("smb://somepath/movie/movie_part_1/file.mkv");
  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path), false);

  paths.emplace_back("smb://somepath/movie/movie_part_2/file.mkv");
  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path), true);
  EXPECT_EQ(path, "stack://smb://somepath/movie/movie_part_1/file.mkv , "
                  "smb://somepath/movie/movie_part_2/file.mkv");

  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path,
                                                "smb://somepath/movie/movie_part_3/file.mkv"),
            true);
  EXPECT_EQ(path, "stack://smb://somepath/movie/movie_part_1/file.mkv , "
                  "smb://somepath/movie/movie_part_2/file.mkv , "
                  "smb://somepath/movie/movie_part_3/file.mkv");

  paths.clear();
  paths.emplace_back("smb://somepath/movie/moviepart1/file.mkv");
  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path), false);

  paths.emplace_back("smb://somepath/movie/moviepart2/file.mkv");
  EXPECT_EQ(CStackDirectory::ConstructStackPath(paths, path), true);
  EXPECT_EQ(path, "stack://smb://somepath/movie/moviepart1/file.mkv , "
                  "smb://somepath/movie/moviepart2/file.mkv");
}

TEST_F(TestStacks, TestGetParentPath)
{
  std::string path{"stack://smb://somepath/movie_part_1.mkv , smb://somepath/movie_part_2.mkv , "
                   "smb://somepath/movie_part_3.mkv"};
  std::string parent{CStackDirectory::GetParentPath(path)};
  EXPECT_EQ(parent, "smb://somepath/");

  path = "stack://smb://somepath/BDMV/index.bdmv , smb://somepath/VIDEO_TS/VIDEO_TS.IFO";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/");

  path = "stack://smb://somepath/movie/movie_part_1/file.mkv , "
         "smb://somepath/movie/movie_part_2/file.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/movie/");

  path = "stack://smb://somepath/movie/moviepart1/file.mkv , "
         "smb://somepath/movie/moviepart2/file.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/movie/");

  path = "stack://smb://somepath/a/b/c/d/e/movie_part_1.mkv , "
         "smb://somepath/a/f/g/h/i/movie_part_2.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/a/");

  path = "stack://smb://somepath/a/b/c/d/e/movie_part_1.mkv , "
         "smb://somepath/a/movie_part_2.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/a/"); // Asymmetric levels

  path = "stack://smb://somepath/a/b/movie_part_1.mkv , "
         "smb://somepath/a/f/g/h/i/movie_part_2.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/a/"); // Asymmetric levels

  path = "stack://smb://somepath/a/b/c/d/e/f/g/h/i/j/k/movie_part_1.mkv , "
         "smb://somepath/a/m/n/o/p/q/r/s/t/u/v/movie_part_2.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "smb://somepath/a/"); // 10 levels

  path = "stack://smb://somepath/a/b/c/d/e/f/g/h/i/j/k/l/movie_part_1.mkv , "
         "smb://somepath/a/m/n/o/p/q/r/s/t/u/v/w/movie_part_2.mkv";
  parent = CStackDirectory::GetParentPath(path);
  EXPECT_EQ(parent, "/"); // Too many levels
}

struct TestStackData
{
  const char* path;
  const char* basePath;
  const char* firstPath;
};

class TestGetStackedTitlePath : public Test, public WithParamInterface<TestStackData>
{
};

constexpr TestStackData Stacks[] = {
    {.path = "stack://smb://somepath/movie_part_1.mkv , smb://somepath/movie_part_2.mkv",
     .basePath = "smb://somepath/movie.mkv",
     .firstPath = "smb://somepath/movie_part_1.mkv"},
    {.path = "stack://smb://somepath/movie_part_1.iso , smb://somepath/movie_part_2.iso",
     .basePath = "smb://somepath/movie.iso",
     .firstPath = "smb://somepath/movie_part_1.iso"},
    {.path =
         "stack://smb://somepath/movie_part_1/movie.iso , smb://somepath/movie_part_2/movie.iso",
     .basePath = "smb://somepath/movie/",
     .firstPath = "smb://somepath/movie_part_1/movie.iso"},
    {.path = "stack://smb://somepath/movie (2000) part 1/movie.iso , smb://somepath/movie (2000) "
             "part 2/movie.iso",
     .basePath = "smb://somepath/movie (2000)/",
     .firstPath = "smb://somepath/movie (2000) part 1/movie.iso"},
    {.path = "stack://D:\\somepath\\movie (2000) part 1\\movie.iso , D:\\somepath\\movie (2000) "
             "part 2\\movie.iso",
     .basePath = "D:\\somepath\\movie (2000)\\",
     .firstPath = "D:\\somepath\\movie (2000) part 1\\movie.iso"},
    {.path = "stack://smb://somepath/movie - part 1/movie.iso , smb://somepath/movie - part "
             "2/movie.iso",
     .basePath = "smb://somepath/movie/",
     .firstPath = "smb://somepath/movie - part 1/movie.iso"},
    {.path = "stack://smb://somepath/movie (2000) - part 1/movie.iso , smb://somepath/movie (2000) "
             "- part "
             "2/movie.iso",
     .basePath = "smb://somepath/movie (2000)/",
     .firstPath = "smb://somepath/movie (2000) - part 1/movie.iso"},
    {.path = "stack://smb://somepath/movie.(2000).part.1/movie.iso , smb://somepath/movie.(2000)."
             "part.2/movie.iso",
     .basePath = "smb://somepath/movie.(2000)/",
     .firstPath = "smb://somepath/movie.(2000).part.1/movie.iso"},
    {.path = "stack://smb://somepath/movie(2000)part1/movie.iso , smb://somepath/movie(2000)"
             "part2/movie.iso",
     .basePath = "smb://somepath/movie(2000)/",
     .firstPath = "smb://somepath/movie(2000)part1/movie.iso"},
    {.path = "stack://smb://somepath/movie_part_1/BDMV/index.bdmv , "
             "smb://somepath/movie_part_2/VIDEO_TS/VIDEO_TS.IFO",
     .basePath = "smb://somepath/movie/",
     .firstPath = "smb://somepath/movie_part_1/BDMV/index.bdmv"},
    {.path =
         "stack://bluray://"
         "udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie_part_1%252fmovie.iso%2f/BDMV/"
         "PLAYLIST/00800.mpls , "
         "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie_part_2%252fmovie.iso%2f/BDMV/"
         "PLAYLIST/00800.mpls",
     .basePath = "smb://somepath/movie/",
     .firstPath =
         "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie_part_1%252fmovie.iso%2f/BDMV/"
         "PLAYLIST/00800.mpls"},
    {.path = "stack://bluray://"
             "udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%2520disc%25201.iso%2f/BDMV/"
             "PLAYLIST/01003.mpls , "
             "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%2520disc%25202.iso%2f/BDMV/"
             "PLAYLIST/01003.mpls",
     .basePath = "smb://somepath/movie.iso",
     .firstPath = "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%2520disc%25201.iso%2f/"
                  "BDMV/PLAYLIST/01003.mpls"},
    {.path = "stack://dvd://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%2520disc%25201.iso%2f/"
             "title/01 , "
             "dvd://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%2520disc%25202.iso%2f/"
             "title/02",
     .basePath = "smb://somepath/movie.iso",
     .firstPath = "dvd://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%2520disc%25201.iso%2f/"
                  "title/01"},
    {.path = "stack://smb://somepath/movie/part 1/movie.iso , smb://somepath/movie/part "
             "2/movie.iso",
     .basePath = "smb://somepath/movie/movie/",
     .firstPath = "smb://somepath/movie/part 1/movie.iso"},
    {.path = "stack://smb://somepath/movie/part 1/BDMV/index.bdmv , smb://somepath/movie/part "
             "2/BDMV/index.bdmv",
     .basePath = "smb://somepath/movie/movie/",
     .firstPath = "smb://somepath/movie/part 1/BDMV/index.bdmv"},
    {.path = "stack://D:\\somepath\\movie\\part 1\\BDMV\\index.bdmv , "
             "D:\\somepath\\movie\\part 2\\BDMV\\index.bdmv",
     .basePath = "D:\\somepath\\movie\\movie\\",
     .firstPath = "D:\\somepath\\movie\\part 1\\BDMV\\index.bdmv"},
    {.path = "stack://bluray://"
             "udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%252fpart%25201%252fmovie.iso%2f/"
             "BDMV/PLAYLIST/01003.mpls , "
             "bluray://"
             "udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%252fpart%25202%252fmovie.iso%2f/"
             "BDMV/PLAYLIST/01003.mpls",
     .basePath = "smb://somepath/movie/movie/",
     .firstPath =
         "bluray://"
         "udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%252fpart%25201%252fmovie.iso%2f/"
         "BDMV/PLAYLIST/01003.mpls"}};

TEST_P(TestGetStackedTitlePath, GetStackedTitlePath)
{
  CFileItem item;
  const std::string path{CStackDirectory::GetStackTitlePath(GetParam().path)};
  EXPECT_EQ(path, GetParam().basePath);
}

INSTANTIATE_TEST_SUITE_P(TestStackDirectory, TestGetStackedTitlePath, ValuesIn(Stacks));

class TestGetFirstStackedFile : public Test, public WithParamInterface<TestStackData>
{
};

TEST_P(TestGetFirstStackedFile, GetFirstStackedFile)
{
  CFileItem item;
  const std::string path{CStackDirectory::GetFirstStackedFile(GetParam().path)};
  EXPECT_EQ(path, GetParam().firstPath);
}

INSTANTIATE_TEST_SUITE_P(TestStackDirectory, TestGetFirstStackedFile, ValuesIn(Stacks));
