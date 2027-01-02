/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/AnnouncementManager.h"
#include "media/MediaSection.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/Artwork.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/dialogs/GUIDialogVideoInfo.h"
#include "video/windows/GUIWindowVideoNav.h"

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI;

namespace
{
//! Answers every question with yes
class CYesDialog : public CGUIDialogYesNo
{
protected:
  void Open_Internal(bool bProcessRenderLoop, const std::string& param) override
  {
    m_bConfirmed = true;
  }
};
} // namespace

//! Removing an item from the library, with deleting files allowed and all questions confirmed
class TestDeleteVideoItem : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousAnnouncements = CServiceBroker::GetAnnouncementManager();
    CServiceBroker::RegisterAnnouncementManager(
        std::make_shared<ANNOUNCEMENT::CAnnouncementManager>());
    // A dialog opened on another thread waits for the application
    CServiceBroker::GetAppMessenger()->SetProcessThread(std::this_thread::get_id());
    // The window manager takes the graphics context's lock to add a dialog
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<GUILIB::TEST::CTestGUIComponent>(
        GUILIB::TEST::CTestGUIComponent::InfoManager::WITH);
    ASSERT_TRUE(m_gui->GetWindowManager().Add(new CYesDialog));

    const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
    m_allowDeletion = settings->GetBool(CSettings::SETTING_FILELISTS_ALLOWFILEDELETION);
    ASSERT_TRUE(settings->SetBool(CSettings::SETTING_FILELISTS_ALLOWFILEDELETION, true));

    // The dialog opens the profile's database itself
    if (!CServiceBroker::GetDatabaseManager().CanOpen("MyVideos"))
    {
      ASSERT_TRUE(CServiceBroker::GetDatabaseManager().Initialize());
    }
    ASSERT_TRUE(m_db.Open());

    m_root = CSpecialProtocol::TranslatePath("special://temp/TestDeleteVideoItem/");
    m_folder = Folder(m_root, "Film");
    m_other = File(m_root, "Other.mkv");
    SetContent(m_root);
  }

  void TearDown() override
  {
    for (const int idMovie : m_movies)
      m_db.DeleteMovie(idMovie);
    if (m_idShow > 0)
      m_db.DeleteTvShow(m_idShow);
    SetContent(m_root, false);
    SetContent(m_folder, false);
    m_db.Close();
    std::erase_if(CMediaSourceSettings::GetInstance().GetSources(MEDIA::MediaSection::VIDEO),
                  [this](const CMediaSource& source)
                  { return source.strPath.starts_with(m_root); });
    XFILE::CDirectory::RemoveRecursive(m_root);
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
        CSettings::SETTING_FILELISTS_ALLOWFILEDELETION, m_allowDeletion);
    m_gui.reset();
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
    CServiceBroker::GetAppMessenger()->SetProcessThread({});
    CServiceBroker::UnregisterAnnouncementManager();
    if (m_previousAnnouncements)
      CServiceBroker::RegisterAnnouncementManager(m_previousAnnouncements);
  }

  static std::string Folder(const std::string& parent, const std::string& name)
  {
    std::string folder{URIUtils::AddFileToFolder(parent, name)};
    URIUtils::AddSlashAtEnd(folder);
    // CUtil would take a name such as Film.iso for an image
    std::error_code error;
    std::filesystem::create_directories(
        std::u8string{reinterpret_cast<const char8_t*>(folder.data()), folder.size()}, error);
    EXPECT_FALSE(error);
    return folder;
  }

  static std::string File(const std::string& folder, const std::string& name)
  {
    const std::string file{URIUtils::AddFileToFolder(folder, name)};
    EXPECT_TRUE(WriteTextFile(file, ""));
    return file;
  }

  void AddMovie(const std::string& file)
  {
    CVideoInfoTag tag;
    tag.m_strTitle = "Film";
    tag.m_strFileNameAndPath = file;
    tag.m_strPath = URIUtils::GetDirectory(file);
    m_idMovie = m_db.SetDetailsForMovie(tag, ART::Artwork{});
    ASSERT_GT(m_idMovie, 0);
    m_movies.push_back(m_idMovie);
  }

  void AddExtra(const std::string& file)
  {
    const int idType{
        m_db.AddVideoVersionType("Trailer", VideoAssetTypeOwner::USER, VideoAssetType::EXTRA)};
    CFileItem item{file, false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, m_idMovie, idType,
                                   VideoAssetType::EXTRA, item));
  }

  //! Sets the content of a folder to movies, as for a source that is scanned, or to none
  void SetContent(const std::string& folder, bool movies = true)
  {
    EXPECT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='%s', strScraper='%s' WHERE idPath=%i", movies ? "movies" : "",
        movies ? "metadata.local" : "", m_db.AddPath(folder))));
  }

  static void AddSource(const std::string& path)
  {
    CMediaSource source;
    source.FromNameAndPaths(path, {path});
    CMediaSourceSettings::GetInstance().GetSources(MEDIA::MediaSection::VIDEO).push_back(source);
  }

  //! \return the item as listed at \p path, nullptr if it isn't there
  static std::shared_ptr<CFileItem> Listed(const std::string& path, int id)
  {
    CFileItemList items;
    EXPECT_TRUE(XFILE::CDirectory::GetDirectory(path, items, "", XFILE::DIR_FLAG_BYPASS_CACHE));
    for (const auto& item : items)
    {
      if (item->HasVideoInfoTag() && item->GetVideoInfoTag()->m_iDbId == id)
        return item;
    }
    return nullptr;
  }

  std::shared_ptr<CFileItem> ListedMovie() const
  {
    return Listed("videodb://movies/titles/", m_idMovie);
  }

  CVideoDatabase m_db;
  std::string m_root;
  std::string m_folder;
  //! A file beside the folder, which has to stay
  std::string m_other;
  //! The movie added last
  int m_idMovie{-1};
  int m_idShow{-1};

private:
  std::vector<int> m_movies;
  GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  std::unique_ptr<GUILIB::TEST::CTestGUIComponent> m_gui;
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_previousAnnouncements;
  bool m_allowDeletion{false};
};

TEST_F(TestDeleteVideoItem, DeletesTheFileOfAMovie)
{
  const std::string file{File(m_folder, "Film.mkv")};
  const std::string beside{File(m_folder, "Film.nfo")};
  AddMovie(file);

  const auto item{ListedMovie()};
  ASSERT_NE(nullptr, item);
  ASSERT_FALSE(item->IsFolder());
  EXPECT_TRUE(CGUIDialogVideoInfo::DeleteVideoItem(item));

  EXPECT_EQ(nullptr, ListedMovie());
  EXPECT_FALSE(XFILE::CFile::Exists(file, false));
  EXPECT_TRUE(XFILE::CFile::Exists(beside, false));
}

TEST_F(TestDeleteVideoItem, DeletesTheFileOfAMovieWithExtras)
{
  const std::string file{File(m_folder, "Film.mkv")};
  const std::string extra{File(m_folder, "Trailer.mkv")};
  AddMovie(file);
  AddExtra(extra);

  // It is listed as a folder, but its path is a file
  const auto item{ListedMovie()};
  ASSERT_NE(nullptr, item);
  ASSERT_TRUE(item->IsFolder());
  EXPECT_TRUE(CGUIDialogVideoInfo::DeleteVideoItem(item));

  EXPECT_EQ(nullptr, ListedMovie());
  EXPECT_FALSE(XFILE::CFile::Exists(file, false));
  EXPECT_TRUE(XFILE::CFile::Exists(extra, false));
}

TEST_F(TestDeleteVideoItem, DeletesTheImageOfAMovieWithExtras)
{
  const std::string image{File(m_folder, "Film.iso")};
  const std::string extra{File(m_folder, "Trailer.mkv")};
  AddMovie(URIUtils::GetBlurayPlaylistPath(image, 1));
  AddExtra(extra);

  const auto item{ListedMovie()};
  ASSERT_NE(nullptr, item);
  ASSERT_TRUE(item->IsFolder());
  EXPECT_TRUE(CGUIDialogVideoInfo::DeleteVideoItem(item));

  EXPECT_FALSE(XFILE::CFile::Exists(image, false));
  EXPECT_TRUE(XFILE::CFile::Exists(extra, false));
}

TEST_F(TestDeleteVideoItem, DeletesTheFolderOfADisc)
{
  AddSource(m_root);
  // With and without a disc folder in it, and named like an image
  for (const auto& [name, discFolder, file] :
       {std::tuple{"Dvd", "VIDEO_TS", "VIDEO_TS.IFO"}, std::tuple{"Loose", "", "VIDEO_TS.IFO"},
        std::tuple{"Film.iso", "", "VIDEO_TS.IFO"}, std::tuple{"Bluray", "BDMV", "index.bdmv"}})
  {
    SCOPED_TRACE(name);
    const std::string folder{Folder(m_root, name)};
    const std::string files{*discFolder ? Folder(folder, discFolder) : folder};
    File(files, "VTS_01_1.VOB");
    AddMovie(File(files, file));

    const auto item{ListedMovie()};
    ASSERT_NE(nullptr, item);
    EXPECT_TRUE(CGUIDialogVideoInfo::DeleteVideoItem(item));

    EXPECT_FALSE(XFILE::CDirectory::Exists(folder, false));
    EXPECT_TRUE(XFILE::CFile::Exists(m_other, false));
  }
}

TEST_F(TestDeleteVideoItem, KeepsTheFolderOfADiscThatOthersPlayFrom)
{
  const std::string film{File(m_folder, "Film.mkv")};
  AddMovie(film);
  const std::string ifo{File(m_folder, "VIDEO_TS.IFO")};
  AddMovie(ifo);

  const auto item{ListedMovie()};
  ASSERT_NE(nullptr, item);
  EXPECT_TRUE(CGUIDialogVideoInfo::DeleteVideoItem(item));

  EXPECT_EQ(nullptr, ListedMovie());
  EXPECT_TRUE(XFILE::CFile::Exists(ifo, false));
  EXPECT_TRUE(XFILE::CFile::Exists(film, false));
}

// The disc lies in a folder of videos, beside one that isn't in the library
TEST_F(TestDeleteVideoItem, KeepsTheFolderOfVideosThatADiscLiesIn)
{
  const std::string videos{Folder(m_folder, "Videos")};
  std::string noSlash{m_folder};
  URIUtils::RemoveSlashAtEnd(noSlash);
  std::string upperCase{m_folder};
  StringUtils::ToUpper(upperCase);
  std::string otherSlashes{m_folder};
  StringUtils::Replace(otherSlashes, '\\', '/');

  // The library knows its folders of videos by their content, whatever this profile's sources are.
  // A source below one of them has none of its own, and may be written in another way.
  for (const auto& [name, content, source] :
       {std::tuple{"content", m_folder, std::string{}}, std::tuple{"none", std::string{}, m_root},
        std::tuple{"source", m_root, m_folder}, std::tuple{"no slash", m_root, noSlash},
        std::tuple{"upper case", m_root, upperCase},
        std::tuple{"other slashes", m_root, otherSlashes},
        std::tuple{"source in it", m_root, videos}})
  {
    for (const std::string& discFolder : {std::string{"VIDEO_TS"}, std::string{}})
    {
      SCOPED_TRACE(name);
      SCOPED_TRACE(discFolder);
      const std::string video{File(Folder(m_folder, "Videos"), "Video.mkv")};
      const std::string ifo{
          File(discFolder.empty() ? m_folder : Folder(m_folder, discFolder), "VIDEO_TS.IFO")};
      SetContent(m_root, content == m_root);
      SetContent(m_folder, content == m_folder);
      auto& sources{CMediaSourceSettings::GetInstance().GetSources(MEDIA::MediaSection::VIDEO)};
      const auto before{sources};
      if (!source.empty())
        AddSource(source);
      AddMovie(ifo);

      const auto item{ListedMovie()};
      const bool deleted{item && CGUIDialogVideoInfo::DeleteVideoItem(item)};
      sources = before;

      EXPECT_TRUE(deleted);
      EXPECT_EQ(nullptr, ListedMovie());
      EXPECT_TRUE(XFILE::CFile::Exists(ifo, false));
      EXPECT_TRUE(XFILE::CFile::Exists(video, false));
    }
  }
}

TEST_F(TestDeleteVideoItem, DeletesTheFolderOfATvShow)
{
  File(m_folder, "S01E01.mkv");
  CVideoInfoTag tag;
  tag.m_strTitle = "Show";
  m_idShow = m_db.SetDetailsForTvShow({m_folder}, tag, ART::Artwork{}, {});
  ASSERT_GT(m_idShow, 0);

  const auto item{Listed("videodb://tvshows/titles/", m_idShow)};
  ASSERT_NE(nullptr, item);
  EXPECT_TRUE(CGUIDialogVideoInfo::DeleteVideoItem(item));

  EXPECT_FALSE(XFILE::CDirectory::Exists(m_folder, false));
  EXPECT_TRUE(XFILE::CFile::Exists(m_other, false));
}

namespace
{
class CTestVideoNav : public CGUIWindowVideoNav
{
public:
  CTestVideoNav() { m_vecItems->SetPath("videodb://movies/sets/"); }
  void Delete(const std::shared_ptr<CFileItem>& item) { OnDeleteItem(item); }
};
} // namespace

TEST_F(TestDeleteVideoItem, DeletingASetRemovesAFlattenedMovieWithItsVersions)
{
  const CScopedSetting flatten{CSettings::SETTING_VIDEOLIBRARY_FLATTENVERSIONS, true};
  AddMovie(File(m_folder, "Film.mkv"));
  CFileItem version{File(m_folder, "Cut.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(
      VideoDbContentType::MOVIES, m_idMovie,
      m_db.AddVideoVersionType("Cut", VideoAssetTypeOwner::USER, VideoAssetType::VERSION),
      VideoAssetType::VERSION, version));
  const int idSet{m_db.AddSet("Set")};
  m_db.SetMovieSet(m_idMovie, idSet);

  const std::string path{"videodb://movies/sets/" + std::to_string(idSet) + "/"};
  CFileItemList before;
  ASSERT_TRUE(XFILE::CDirectory::GetDirectory(path, before, "", XFILE::DIR_FLAG_BYPASS_CACHE));
  EXPECT_EQ(2, before.Size());

  // A refusal is shown in a dialog, which another thread would wait for
  CServiceBroker::GetAppMessenger()->SetGUIThread(std::this_thread::get_id());
  CTestVideoNav window;
  const auto set{std::make_shared<CFileItem>(path, true)};
  window.Delete(set);
  CServiceBroker::GetAppMessenger()->SetGUIThread({});

  EXPECT_EQ(nullptr, ListedMovie());
}

TEST_F(TestDeleteVideoItem, DeletingAFilteredSetRemovesAMovieListedByAnotherVersion)
{
  const CScopedSetting flatten{CSettings::SETTING_VIDEOLIBRARY_FLATTENVERSIONS, true};
  AddMovie(File(m_folder, "Film.mkv"));
  CFileItem version{File(m_folder, "Cut.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(
      VideoDbContentType::MOVIES, m_idMovie,
      m_db.AddVideoVersionType("Cut", VideoAssetTypeOwner::USER, VideoAssetType::VERSION),
      VideoAssetType::VERSION, version));
  const int idSet{m_db.AddSet("Set")};
  m_db.SetMovieSet(m_idMovie, idSet);

  // Lists the version that isn't the default one only
  const std::string path{
      "videodb://movies/sets/" + std::to_string(idSet) + "/?xsp=" +
      CURL::Encode(R"({"type":"movies","rules":{"and":[{"field":"filename","operator":"is",)"
                   R"("value":["Cut.mkv"]}]}})")};
  CFileItemList before;
  ASSERT_TRUE(XFILE::CDirectory::GetDirectory(path, before, "", XFILE::DIR_FLAG_BYPASS_CACHE));
  ASSERT_EQ(1, before.Size());
  ASSERT_FALSE(before[0]->GetVideoInfoTag()->IsDefaultVideoVersion());

  CServiceBroker::GetAppMessenger()->SetGUIThread(std::this_thread::get_id());
  CTestVideoNav window;
  window.Delete(std::make_shared<CFileItem>(path, true));
  CServiceBroker::GetAppMessenger()->SetGUIThread({});

  EXPECT_EQ(nullptr, ListedMovie());
}
