/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "TextureCacheJob.h"
#include "TextureDatabase.h"
#include "dialogs/GUIDialogProgress.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "imagefiles/ImageFileURL.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "platform/Filesystem.h"
#include "rendering/RenderSystem.h"
#include "utils/URIUtils.h"
#include "windowing/WinSystem.h"

#if defined(HAS_GLES)
#include "rendering/gles/RenderSystemGLES.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;

namespace
{
// 2x2 images, one opaque and one with transparency, which the cache stores as .jpg and .png
const std::vector<uint8_t> OPAQUE_PNG{
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
    0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xfd,
    0xd4, 0x9a, 0x73, 0x00, 0x00, 0x00, 0x0f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60,
    0x60, 0xf8, 0x0f, 0x46, 0x60, 0x0a, 0x00, 0x17, 0xf6, 0x03, 0xfd, 0x7e, 0xeb, 0x37, 0xf3,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
const std::vector<uint8_t> TRANSPARENT_PNG{
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
    0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00, 0x00, 0x72,
    0xb6, 0x0d, 0x24, 0x00, 0x00, 0x00, 0x11, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8,
    0xcf, 0xc0, 0xd0, 0x00, 0xc2, 0x0c, 0x30, 0x06, 0x00, 0x38, 0xe8, 0x05, 0xfd, 0x11, 0x33,
    0x30, 0xc9, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
// A 2x2 image of a type an export converts, rather than copying it
const std::vector<uint8_t> BMP{
    0x42, 0x4d, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x00,
    0x28, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x13, 0x0b, 0x00, 0x00,
    0x13, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00};

#if defined(HAS_GLES)
// A GLES texture takes the render system for a GLES one
class CTestRenderSystem : public CRenderSystemGLES
{
public:
  void SetVSyncImpl(bool enable) override {}
  void PresentRenderImpl(bool rendered) override {}
};
#else
class CTestRenderSystem : public CRenderSystemBase
{
public:
  bool InitRenderSystem() override { return true; }
  bool DestroyRenderSystem() override { return true; }
  bool ResetRenderSystem(int width, int height) override { return true; }
  bool BeginRender() override { return true; }
  bool EndRender() override { return true; }
  void PresentRender(bool rendered, bool videoLayer) override {}
  bool ClearBuffers(KODI::UTILS::COLOR::Color color) override { return true; }
  bool IsExtSupported(const char* extension) const override { return false; }
  void SetViewPort(const CRect& viewPort) override {}
  void GetViewPort(CRect& viewPort) override {}
  void SetScissors(const CRect& rect) override {}
  void ResetScissors() override {}
  void CaptureStateBlock() override {}
  void ApplyStateBlock() override {}
  void SetCameraPosition(const CPoint& camera,
                         int screenWidth,
                         int screenHeight,
                         float stereoFactor) override
  {
  }
};
#endif

// Loading an image asks the render system for its maximum texture size
class CTestWinSystem : public CWinSystemBase
{
public:
  CRenderSystemBase* GetRenderSystem() override { return &m_renderSystem; }
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override
  {
    return true;
  }
  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override { return true; }
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override
  {
    return true;
  }
  void Register(IDispResource* resource) override {}
  void Unregister(IDispResource* resource) override {}

private:
  CTestRenderSystem m_renderSystem;
};

void WriteFile(const std::string& path, const std::vector<uint8_t>& data)
{
  CFile file;
  ASSERT_TRUE(file.OpenForWrite(path, true));
  ASSERT_EQ(static_cast<ssize_t>(data.size()), file.Write(data.data(), data.size()));
}

class TestGUI : public CGUIComponent
{
public:
  TestGUI() : CGUIComponent(false)
  {
    m_pWindowManager = std::make_unique<CGUIWindowManager>();
    m_pWindowManager->Add(new CGUIDialogProgress);
    m_guiInfoManager = std::make_unique<CGUIInfoManager>();
    CServiceBroker::RegisterGUI(this);
  }
  ~TestGUI() override { m_pWindowManager.reset(); }
};

std::vector<uint8_t> ReadFile(const std::string& path)
{
  std::vector<uint8_t> data;
  CFile().LoadFile(path, data);
  return data;
}
} // namespace

class TestTextureCache : public testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    gui = std::make_unique<TestGUI>();
    CServiceBroker::GetAppMessenger()->SetGUIThread(std::this_thread::get_id());
    CServiceBroker::GetAppMessenger()->SetProcessThread(std::this_thread::get_id());

    if (!CServiceBroker::GetDatabaseManager().CanOpen("Textures"))
    {
      ASSERT_TRUE(CServiceBroker::GetDatabaseManager().Initialize());
    }

    // For sources and destinations. Not under special://temp, which the cache takes as already
    // cached
    std::error_code ec;
    m_tempPath = KODI::PLATFORM::FILESYSTEM::create_temp_directory(ec);
    ASSERT_FALSE(ec);

    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
    m_cache->Initialize();
    CServiceBroker::RegisterTextureCache(m_cache);
  }

  void TearDown() override
  {
    m_cache->Deinitialize();
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterTextureCache();
    CServiceBroker::UnregisterJobManager();
    gui.reset();
    CServiceBroker::UnregisterWinSystem();

    std::error_code ec;
    std::filesystem::remove_all(
        std::u8string{reinterpret_cast<const char8_t*>(m_tempPath.data()), m_tempPath.size()}, ec);
  }

  //! \brief Write an image as a local file
  std::string AddSource(const std::string& name, const std::vector<uint8_t>& image) const
  {
    const std::string source{URIUtils::AddFileToFolder(m_tempPath, name)};
    WriteFile(source, image);
    return source;
  }

  //! \brief Add a database row for the image, without a hash, naming a cached file that isn't there
  std::string AddStaleRow(const std::string& source, const std::string& extension)
  {
    CTextureDetails details;
    details.file = CTextureCache::GetCacheFile(source) + extension;
    EXPECT_TRUE(m_cache->AddCachedTexture(source, details));
    return CTextureCache::GetCachedPath(details.file);
  }

  //! \brief The cached file of an image, once it is there
  std::string WaitForCachedFile(const std::string& source)
  {
    for (auto waited = 0ms; waited < 10s; waited += 50ms)
    {
      bool needsRecaching{false};
      const std::string cached{m_cache->CheckCachedImage(source, needsRecaching)};
      if (!cached.empty() && CFile::Exists(cached))
        return cached;
      std::this_thread::sleep_for(50ms);
    }
    return {};
  }

  std::string m_tempPath;
  CTestWinSystem m_winSystem;
  std::unique_ptr<TestGUI> gui;
  std::shared_ptr<CTextureCache> m_cache{std::make_shared<CTextureCache>()};
};

TEST_F(TestTextureCache, BackgroundCacheImageCachesAgainWhereTheFileHasGone)
{
  const std::string source{AddSource("background.png", OPAQUE_PNG)};
  const std::string cached{AddStaleRow(source, ".jpg")};

  m_cache->BackgroundCacheImage(source);

  EXPECT_EQ(cached, WaitForCachedFile(source));
}

// As a scan holds back what earlier scans deferred while it runs
TEST_F(TestTextureCache, DeferredImagesWaitWhileHeldBack)
{
  std::vector<std::string> sources;
  std::vector<CTextureCache::ImageToCache> images;
  for (const char* name : {"deferred1.png", "deferred2.png", "deferred3.png"})
  {
    sources.emplace_back(AddSource(name, OPAQUE_PNG));
    images.push_back({sources.back(), ""});
  }

  {
    const CTextureCache::CHoldDeferredImages hold{m_cache};
    m_cache->DeferCacheImages(images);
    std::this_thread::sleep_for(300ms);
    for (const auto& source : sources)
      EXPECT_FALSE(m_cache->HasCachedImage(source)) << source;
    EXPECT_TRUE(m_cache->IsCaching());
  }

  for (const auto& source : sources)
    EXPECT_FALSE(WaitForCachedFile(source).empty()) << source;
}

// Images handed to BackgroundCacheImage() meanwhile, as browsing finds them, wait behind as few as
// can be cached at once, and one more, not behind all of them
TEST_F(TestTextureCache, DeferredImagesAreHandedOnAFewAtATime)
{
  const size_t handedOn{std::max(1U, CJobManager::GetMaxPausableWorkers() / 2) + 1U};
  const size_t count{handedOn + 5};
  std::vector<std::string> sources;
  std::vector<CTextureCache::ImageToCache> images;
  for (size_t i = 0; i < count; ++i)
  {
    sources.emplace_back(AddSource("few" + std::to_string(i) + ".png", OPAQUE_PNG));
    images.push_back({sources.back(), ""});
  }

  // Those handed on stay queued while the texture cache's jobs are paused, and once they aren't,
  // only those are cached while the rest are held back
  const auto jobManager{CServiceBroker::GetJobManager()};
  jobManager->PauseJobs();
  m_cache->DeferCacheImages(images);
  std::optional<CTextureCache::CHoldDeferredImages> hold{std::in_place, m_cache};
  jobManager->UnPauseJobs();

  const auto cached{[this, &sources]
                    {
                      return std::ranges::count_if(sources, [this](const std::string& source)
                                                   { return m_cache->HasCachedImage(source); });
                    }};
  for (auto waited = 0ms; waited < 10s && cached() < static_cast<ptrdiff_t>(handedOn);
       waited += 50ms)
    std::this_thread::sleep_for(50ms);
  std::this_thread::sleep_for(300ms);
  EXPECT_EQ(static_cast<ptrdiff_t>(handedOn), cached());
  for (size_t i = 0; i < count; ++i)
    EXPECT_EQ(i < handedOn, m_cache->HasCachedImage(sources[i])) << sources[i];

  hold.reset();
  for (const auto& source : sources)
    EXPECT_FALSE(WaitForCachedFile(source).empty()) << source;
}

TEST_F(TestTextureCache, DeinitializeDropsTheDeferredImages)
{
  const std::string source{AddSource("dropped.png", OPAQUE_PNG)};
  {
    const CTextureCache::CHoldDeferredImages hold{m_cache};
    m_cache->DeferCacheImages({{source, ""}});
    m_cache->Deinitialize();
    EXPECT_FALSE(m_cache->IsCaching());
  }
  m_cache->Initialize();

  std::this_thread::sleep_for(300ms);
  EXPECT_FALSE(m_cache->IsCaching());
  EXPECT_FALSE(m_cache->HasCachedImage(source));
}

// As a profile switch holds the profile's lock, which a look-up takes, while Deinitialize() waits
// for the deferred images' lock, an image is looked up without that one. Here another connection
// holding the texture database keeps the look-up waiting, and the image is still to be cached.
TEST_F(TestTextureCache, DeferredImagesAreLookedUpWithoutTheirLock)
{
  const std::string source{AddSource("lookedup.png", OPAQUE_PNG)};
  CTextureDatabase other;
  ASSERT_TRUE(other.Open());
  ASSERT_TRUE(other.ExecuteQuery("BEGIN EXCLUSIVE"));
  std::future<void> deferred{std::async(std::launch::async, [this, &source]
                                        { m_cache->DeferCacheImages({{source, ""}}); })};
  std::this_thread::sleep_for(300ms);
  std::future<bool> caching{
      std::async(std::launch::async, [this] { return m_cache->IsCaching(); })};
  const bool answered{caching.wait_for(5s) == std::future_status::ready};
  EXPECT_TRUE(other.ExecuteQuery("ROLLBACK"));
  deferred.wait();
  other.Close();

  EXPECT_TRUE(answered);
  EXPECT_TRUE(caching.get());
  EXPECT_FALSE(WaitForCachedFile(source).empty());
}

// Images deferred once the job manager has stopped, as Kodi exits, are neither looked up nor lost
// on the way to a queue that takes none
TEST_F(TestTextureCache, DeferredImagesWaitWhileTheJobManagerIsStopped)
{
  const std::string source{AddSource("stopped.png", OPAQUE_PNG)};
  const auto jobManager{CServiceBroker::GetJobManager()};
  jobManager->CancelJobs();
  m_cache->DeferCacheImages({{source, ""}});
  jobManager->Restart();
  m_cache->DeferCacheImages({});

  EXPECT_FALSE(WaitForCachedFile(source).empty());
}

TEST_F(TestTextureCache, ExportCachesAgainWhereTheFileHasGone)
{
  const std::string source{AddSource("export.png", OPAQUE_PNG)};
  const std::string cached{AddStaleRow(source, ".jpg")};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "export-poster")};

  EXPECT_TRUE(m_cache->Export(source, destination, false));

  EXPECT_TRUE(CFile::Exists(destination + ".jpg"));
  EXPECT_TRUE(CFile::Exists(cached));
}

TEST_F(TestTextureCache, ExportFetchesNothingForADestinationItWontWrite)
{
  const std::string source{AddSource("existing.png", OPAQUE_PNG)};
  const std::string cached{AddStaleRow(source, ".jpg")};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "existing-poster")};
  const std::vector<uint8_t> existing{'o', 'l', 'd'};
  WriteFile(destination + ".jpg", existing);

  EXPECT_FALSE(m_cache->Export(source, destination, false));

  EXPECT_EQ(existing, ReadFile(destination + ".jpg"));
  EXPECT_FALSE(CFile::Exists(cached));
}

TEST_F(TestTextureCache, ExportNamesAnImageCachedAgainByItsNewType)
{
  const std::string source{AddSource("newtype.png", TRANSPARENT_PNG)};
  AddStaleRow(source, ".jpg");
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "newtype-clearlogo")};

  EXPECT_TRUE(m_cache->Export(source, destination, false));

  EXPECT_TRUE(CFile::Exists(destination + ".png"));
  EXPECT_FALSE(CFile::Exists(destination + ".jpg"));
}

TEST_F(TestTextureCache, ExportKeepsAnExistingDestinationOfTheNewType)
{
  const std::string source{AddSource("newtypeexisting.png", TRANSPARENT_PNG)};
  AddStaleRow(source, ".jpg");
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "newtypeexisting-clearlogo")};
  const std::vector<uint8_t> existing{'o', 'l', 'd'};
  WriteFile(destination + ".png", existing);

  EXPECT_FALSE(m_cache->Export(source, destination, false));

  EXPECT_EQ(existing, ReadFile(destination + ".png"));
  EXPECT_FALSE(CFile::Exists(destination + ".jpg"));
}

TEST_F(TestTextureCache, ExportCopiesAnImageNotCachedYetFromItsSource)
{
  const std::string source{AddSource("uncached.png", OPAQUE_PNG)};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "uncached-poster")};

  EXPECT_TRUE(m_cache->Export(source, destination, false, CTextureCache::UncachedImage::COPY));

  EXPECT_EQ(OPAQUE_PNG, ReadFile(destination + ".png"));
  EXPECT_FALSE(m_cache->HasCachedImage(source));
}

TEST_F(TestTextureCache, ExportCachesAFlippedImageNotCachedYet)
{
  // Copied as it is, the image would lose the flip that caching it applies
  const std::string source{AddSource("flipped.png", OPAQUE_PNG)};
  IMAGE_FILES::CImageFileURL imageURL{IMAGE_FILES::CImageFileURL::FromFile(source)};
  imageURL.flipped = true;
  const std::string image{imageURL.ToString()};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "flipped-fanart")};

  EXPECT_TRUE(m_cache->Export(image, destination, false, CTextureCache::UncachedImage::COPY));

  bool needsRecaching{false};
  const std::string cached{m_cache->CheckCachedImage(image, needsRecaching)};
  ASSERT_FALSE(cached.empty());
  EXPECT_EQ(ReadFile(cached), ReadFile(destination + ".jpg"));
}

TEST_F(TestTextureCache, ExportCreatesTheFolderOfAnImageNotCachedYet)
{
  const std::string source{AddSource("newfolder.png", OPAQUE_PNG)};
  const std::string destination{URIUtils::AddFileToFolder(
      URIUtils::AddFileToFolder(m_tempPath, "newfolder"), "newfolder-poster")};

  EXPECT_TRUE(m_cache->Export(source, destination, false, CTextureCache::UncachedImage::COPY));

  EXPECT_EQ(OPAQUE_PNG, ReadFile(destination + ".png"));
}

TEST_F(TestTextureCache, ExportCachesAnImageNotCachedYetWhereAsked)
{
  const std::string source{AddSource("uncachedlisted.png", OPAQUE_PNG)};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "uncachedlisted-poster")};

  EXPECT_TRUE(m_cache->Export(source, destination, false, CTextureCache::UncachedImage::CACHE));

  EXPECT_TRUE(CFile::Exists(destination + ".jpg"));
  EXPECT_TRUE(m_cache->HasCachedImage(source));
}

TEST_F(TestTextureCache, ExportCachesAnImageNotCachedYetOfAnotherType)
{
  const std::string source{AddSource("uncached.bmp", BMP)};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "uncachedbmp-poster")};

  EXPECT_TRUE(m_cache->Export(source, destination, false, CTextureCache::UncachedImage::COPY));

  EXPECT_TRUE(CFile::Exists(destination + ".jpg"));
  EXPECT_TRUE(m_cache->HasCachedImage(source));
}

TEST_F(TestTextureCache, ExportWritesNothingForASourceThatIsntAnImage)
{
  const std::string source{AddSource("notanimage.png", {'<', 'h', 't', 'm', 'l', '>'})};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "notanimage-poster")};

  EXPECT_FALSE(m_cache->Export(source, destination, false, CTextureCache::UncachedImage::COPY));

  EXPECT_FALSE(CFile::Exists(destination + ".png"));
  EXPECT_FALSE(CFile::Exists(destination + ".jpg"));
}

TEST_F(TestTextureCache, ExportFetchesNothingNotCachedYetForADestinationItWontWrite)
{
  const std::string source{AddSource("uncachedexisting.png", TRANSPARENT_PNG)};
  const std::string destination{
      URIUtils::AddFileToFolder(m_tempPath, "uncachedexisting-clearlogo")};
  const std::vector<uint8_t> existing{'o', 'l', 'd'};
  WriteFile(destination + ".jpg", existing);

  EXPECT_FALSE(m_cache->Export(source, destination, false, CTextureCache::UncachedImage::COPY));

  EXPECT_EQ(existing, ReadFile(destination + ".jpg"));
  EXPECT_FALSE(CFile::Exists(destination + ".png"));
  EXPECT_FALSE(m_cache->HasCachedImage(source));
}

TEST_F(TestTextureCache, ExportLeavesAnImageNotCachedYetWhereNotRetrievingAllArt)
{
  const std::string source{AddSource("notretrieved.png", OPAQUE_PNG)};
  const std::string destination{URIUtils::AddFileToFolder(m_tempPath, "notretrieved-poster")};

  EXPECT_FALSE(m_cache->Export(source, destination, true, CTextureCache::UncachedImage::SKIP));

  EXPECT_FALSE(CFile::Exists(destination + ".jpg"));
  EXPECT_FALSE(m_cache->HasCachedImage(source));
}

TEST_F(TestTextureCache, CleanAllUnusedImagesFinishesTheJobWhenTheDialogCloses)
{
  // The cleaner only picks up images unused for over 30 days
  for (int i = 0; i < 1000; ++i)
    AddStaleRow("cleansource" + std::to_string(i), ".jpg");

  CTextureDatabase db;
  ASSERT_TRUE(db.Open());
  ASSERT_TRUE(db.ExecuteQuery("UPDATE sizes SET lastusetime=datetime('now','-31 days')"));

  // A dialog never activates in this harness, so the wait ends as it does when the
  // dialog closes mid-clean. Enough rows that the clean cannot finish within the
  // wait's first tick: where the caller waits on the dialog, it returns while rows
  // are still being deleted.
  EXPECT_TRUE(m_cache->CleanAllUnusedImages());

  CTextureDatabase check;
  ASSERT_TRUE(check.Open());
  EXPECT_TRUE(check.GetOldestCachedImages(100).empty());
}
