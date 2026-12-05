/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TextureCache.h"

#include "ServiceBroker.h"
#include "TextureCacheJob.h"
#include "URL.h"
#include "commons/ilog.h"
#include "dialogs/GUIDialogProgress.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/Texture.h"
#include "imagefiles/ImageCacheCleaner.h"
#include "imagefiles/ImageFileURL.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "profiles/ProfileManager.h"
#include "settings/SettingsComponent.h"
#include "utils/Crc32.h"
#include "utils/Mime.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace XFILE;
using namespace std::chrono_literals;

namespace
{
//! A backlog of this many images queued in the background is logged once it is handled
constexpr size_t BACKLOG_LOGGED{100};

//! \brief Images to cache at once in the background
unsigned int BackgroundJobsAtOnce()
{
  return std::max(1U, CJobManager::GetMaxPausableWorkers() / 2);
}
} // namespace

CTextureCache::CTextureCache()
  : CJobQueue(false, 1, CJob::PRIORITY_LOW_PAUSABLE), m_cleanTimer{[this]() { CleanTimer(); }}
{
}

CTextureCache::~CTextureCache()
{
  // Before the queue's jobs are cancelled, so that none finishing meanwhile hands more on
  {
    std::unique_lock lock(m_deferredSection);
    m_deferredImages.clear();
    ++m_deinitialized;
  }
  // The caching queue's callbacks use its members and this object's, which go before the queue's
  // own destructor waits for those callbacks
  m_cachingQueue.CancelJobs();
  if (const auto jobManager = CServiceBroker::GetJobManager())
    jobManager->RemoveCallback(&m_cachingQueue);
}

CTextureCache::CCachingQueue::CCachingQueue(CTextureCache& cache)
  : CJobQueue(false, BackgroundJobsAtOnce(), CJob::PRIORITY_LOW_PAUSABLE),
    m_cache(cache)
{
}

void CTextureCache::CCachingQueue::Queue(CJob* job)
{
  {
    std::unique_lock lock(m_backlogLock);
    if (!IsProcessing())
    {
      m_backlog = 0;
      m_backlogSince = std::chrono::steady_clock::now();
    }
  }
  AddJob(job);
}

void CTextureCache::CCachingQueue::OnJobComplete(unsigned int jobID, bool success, CJob* job)
{
  if (strcmp(job->GetType(), CTextureCacheJob::JOB_TYPE_CACHE_IMAGE) == 0)
    m_cache.OnCachingComplete(success, static_cast<CTextureCacheJob*>(job));
  {
    // Whether it cached its image or not, as the backlog waited for it either way. Before it leaves
    // the queue, as another leaving it at once may find the queue empty and log the backlog.
    std::unique_lock lock(m_backlogLock);
    ++m_backlog;
  }
  CJobQueue::OnJobComplete(jobID, success, job);
  m_cache.FeedDeferredImages();

  // A backlog as a scan leaves is logged as it is cached, a few images as browsing finds them not
  size_t cached{0};
  std::chrono::steady_clock::duration took{};
  {
    std::unique_lock lock(m_backlogLock);
    if (IsProcessing() || m_backlog < BACKLOG_LOGGED)
      return;
    cached = std::exchange(m_backlog, 0);
    took = std::chrono::steady_clock::now() - m_backlogSince;
  }
  CLog::Log(LOGINFO, "CTextureCache: Handled {} images queued in the background, in {:.1f} s",
            cached, std::chrono::duration<double>(took).count());
}

void CTextureCache::Initialize()
{
  m_cleanTimer.Start(60s);
  std::unique_lock lock(m_databaseSection);
  if (!m_database.IsOpen())
    m_database.Open();
}

void CTextureCache::Deinitialize()
{
  m_cleanTimer.Stop(true);
  // Before the queue's jobs are cancelled, so that none finishing meanwhile hands more on
  {
    std::unique_lock lock(m_deferredSection);
    m_deferredImages.clear();
    ++m_deinitialized;
  }
  m_cachingQueue.CancelJobs();
  CancelJobs();

  std::unique_lock lock(m_databaseSection);
  m_database.Close();
}

bool CTextureCache::IsCachedImage(const std::string &url) const
{
  if (url.empty())
    return false;

  if (!CURL::IsFullPath(url))
    return true;

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  return URIUtils::PathHasParent(url, "special://skin", true) ||
      URIUtils::PathHasParent(url, "special://temp", true) ||
      URIUtils::PathHasParent(url, "resource://", true) ||
      URIUtils::PathHasParent(url, "androidapp://", true)   ||
      URIUtils::PathHasParent(url, profileManager->GetThumbnailsFolder(), true);
}

bool CTextureCache::HasCachedImage(const std::string &url)
{
  CTextureDetails details;
  std::string cachedImage(GetCachedImage(url, details));
  return (!cachedImage.empty() && cachedImage != url);
}

std::string CTextureCache::GetCachedImage(const std::string &image, CTextureDetails &details, bool trackUsage)
{
  std::string url = IMAGE_FILES::ToCacheKey(image);
  if (url.empty())
    return "";
  if (IsCachedImage(url))
    return url;

  // lookup the item in the database
  if (GetCachedTexture(url, details))
  {
    if (details.file.empty())
      return {};

    if (trackUsage)
      IncrementUseCount(details);
    return GetCachedPath(details.file);
  }
  return "";
}

std::string CTextureCache::CheckCachedImage(const std::string &url, bool &needsRecaching)
{
  CTextureDetails details;
  std::string path(GetCachedImage(url, details, true));
  needsRecaching = !details.hash.empty();
  if (!path.empty())
    return path;
  return "";
}

void CTextureCache::BackgroundCacheImage(const std::string& url, const std::string& knownHash)
{
  if (std::unique_ptr<CTextureCacheJob> job{MakeCacheJob(url, knownHash)})
    m_cachingQueue.Queue(job.release());
}

std::unique_ptr<CTextureCacheJob> CTextureCache::MakeCacheJob(const std::string& url,
                                                              const std::string& knownHash)
{
  if (url.empty())
    return nullptr;

  CTextureDetails details;
  std::string path(GetCachedImage(url, details));
  // A row whose file has gone is cached again, the job replacing the row
  if (!path.empty() && details.hash.empty() && (details.file.empty() || CFile::Exists(path)))
    return nullptr; // image is already cached and doesn't need to be checked further

  path = IMAGE_FILES::ToCacheKey(url);
  if (path.empty())
    return nullptr;

  // needs (re)caching
  return std::make_unique<CTextureCacheJob>(path, details, knownHash);
}

void CTextureCache::DeferCacheImages(std::vector<ImageToCache> images)
{
  {
    std::unique_lock lock(m_deferredSection);
    std::ranges::move(images, std::back_inserter(m_deferredImages));
  }
  FeedDeferredImages();
}

void CTextureCache::FeedDeferredImages()
{
  // One thread hands images on at a time, so that no more than one is left waiting. Another that
  // finds it doing so leaves it to it, as it looks again before it stops. An image found cached
  // already, or waiting already, is handed on without anything left waiting.
  std::unique_lock lock(m_deferredSection);
  if (m_feeding)
    return;
  m_feeding = true;
  // Not once the job manager has stopped, as Kodi exits: it takes no job, so none is left waiting
  while (m_deferredHolds == 0 && !m_deferredImages.empty() && !m_cachingQueue.HasWaiting() &&
         CServiceBroker::GetJobManager()->IsRunning())
  {
    const ImageToCache image{std::move(m_deferredImages.front())};
    m_deferredImages.pop_front();
    const unsigned int deinitialized{m_deinitialized};
    // Looked up without the lock: the look-up takes the profile's lock, which a profile switch
    // holds while Deinitialize() waits for this one
    lock.unlock();
    std::unique_ptr<CTextureCacheJob> job{MakeCacheJob(image.url, image.knownHash)};
    lock.lock();
    if (job && deinitialized == m_deinitialized)
      m_cachingQueue.Queue(job.release());
  }
  m_feeding = false;
}

CTextureCache::CHoldDeferredImages::CHoldDeferredImages(std::shared_ptr<CTextureCache> cache)
  : m_cache(std::move(cache))
{
  if (!m_cache)
    return;

  std::unique_lock lock(m_cache->m_deferredSection);
  ++m_cache->m_deferredHolds;
}

CTextureCache::CHoldDeferredImages::~CHoldDeferredImages()
{
  if (!m_cache)
    return;

  {
    std::unique_lock lock(m_cache->m_deferredSection);
    --m_cache->m_deferredHolds;
  }
  m_cache->FeedDeferredImages();
}

bool CTextureCache::IsCaching() const
{
  const bool deferred{[this]
                      {
                        std::unique_lock lock(m_deferredSection);
                        // One being looked up has left the deque but isn't queued yet
                        return !m_deferredImages.empty() || m_feeding;
                      }()};
  // As the queue does, only while the job manager is running to cache them
  return (deferred && CServiceBroker::GetJobManager()->IsRunning()) ||
         m_cachingQueue.IsProcessing();
}

bool CTextureCache::StartCacheImage(const std::string& image)
{
  std::unique_lock lock(m_processingSection);
  std::set<std::string>::iterator i = m_processinglist.find(image);
  if (i == m_processinglist.end())
  {
    m_processinglist.insert(image);
    return true;
  }
  return false;
}

std::string CTextureCache::CacheImage(const std::string& image, const std::string& knownHash)
{
  return CacheImage(image, nullptr, nullptr, 0, 0, CAspectRatio::CENTER, knownHash);
}

std::string CTextureCache::CacheImage(
    const std::string& image,
    std::unique_ptr<CTexture>* texture /*= nullptr*/,
    CTextureDetails* details /*= nullptr*/,
    unsigned int idealWidth /*= 0*/,
    unsigned int idealHeight /*= 0*/,
    CAspectRatio::AspectRatio aspectRatio /*= CAspectRatio::CENTER*/,
    const std::string& knownHash /*= ""*/)
{
  std::string url = IMAGE_FILES::ToCacheKey(image);
  if (url.empty())
    return "";

  if (StartCacheImage(url))
  {
    // Retrieve the hash the image was last cached with, so an unchanged source can be revalidated
    CTextureDetails cached;
    GetCachedImage(url, cached);

    CTextureDetails oldDetails{cached};
    if (texture)
      oldDetails.file.clear();

    // cache the texture directly. The url was reserved above, so this job owns that reservation
    CTextureCacheJob job(url, oldDetails, knownHash);
    job.m_holdsProcessingClaim = true;

    const bool success = job.CacheTexture();
    OnCachingComplete(success, &job);
    if (!success)
      return "";

    // Unchanged, so the copy already in the cache stands
    if (job.m_details.hashRevalidated)
    {
      if (details)
        *details = cached;
      return GetCachedPath(cached.file);
    }

    if (details)
      *details = job.m_details;

    const std::string cachedPath = GetCachedPath(job.m_details.file);
    if (texture)
      *texture = CTexture::LoadFromFile(cachedPath, idealWidth, idealHeight, aspectRatio);
    return cachedPath;
  }

  // wait for currently processing job to end
  while (true)
  {
    m_completeEvent.Wait(1000ms);
    {
      std::unique_lock lock(m_processingSection);
      if (!m_processinglist.contains(url))
        break;
    }
  }
  CTextureDetails tempDetails;
  if (!details)
    details = &tempDetails;

  std::string cachedpath = GetCachedImage(url, *details, true);
  if (!cachedpath.empty())
  {
    if (texture)
      *texture = CTexture::LoadFromFile(cachedpath, idealWidth, idealHeight, aspectRatio);
  }
  else
  {
    CLog::Log(LOGDEBUG, "CTextureCache::{} - Return NULL texture because cache is not ready",
              __FUNCTION__);
  }

  return cachedpath;
}

bool CTextureCache::CacheImage(const std::string &image, CTextureDetails &details)
{
  std::string path = GetCachedImage(image, details);
  if (path.empty()) // not cached
    path = CacheImage(image, NULL, &details);

  return !path.empty();
}

void CTextureCache::ClearCachedImage(const std::string& image, bool deleteSource /*= false */)
{
  //! @todo This can be removed when the texture cache covers everything.
  const std::string url = IMAGE_FILES::ToCacheKey(image);
  std::string path = deleteSource ? url : "";
  std::string cachedFile;
  if (ClearCachedTexture(url, cachedFile))
    path = GetCachedPath(cachedFile);
  if (CFile::Exists(path))
    CFile::Delete(path);
  path = URIUtils::ReplaceExtension(path, ".dds");
  if (CFile::Exists(path))
    CFile::Delete(path);
}

bool CTextureCache::ClearCachedImage(int id)
{
  std::string cachedFile;
  if (ClearCachedTexture(id, cachedFile))
  {
    cachedFile = GetCachedPath(cachedFile);
    if (CFile::Exists(cachedFile))
      CFile::Delete(cachedFile);
    cachedFile = URIUtils::ReplaceExtension(cachedFile, ".dds");
    if (CFile::Exists(cachedFile))
      CFile::Delete(cachedFile);
    return true;
  }
  return false;
}

bool CTextureCache::GetCachedTexture(const std::string &url, CTextureDetails &details)
{
  std::unique_lock lock(m_databaseSection);
  return m_database.GetCachedTexture(url, details);
}

bool CTextureCache::AddCachedTexture(const std::string &url, const CTextureDetails &details)
{
  std::unique_lock lock(m_databaseSection);
  return m_database.AddCachedTexture(url, details);
}

void CTextureCache::IncrementUseCount(const CTextureDetails &details)
{
  static const size_t count_before_update = 100;
  std::unique_lock lock(m_useCountSection);
  m_useCounts.reserve(count_before_update);
  m_useCounts.push_back(details);
  if (m_useCounts.size() >= count_before_update)
  {
    AddJob(new CTextureUseCountJob(m_useCounts));
    m_useCounts.clear();
  }
}

bool CTextureCache::SetCachedTextureValid(const std::string &url, bool updateable)
{
  std::unique_lock lock(m_databaseSection);
  return m_database.SetCachedTextureValid(url, updateable);
}

bool CTextureCache::ClearCachedTexture(const std::string &url, std::string &cachedURL)
{
  std::unique_lock lock(m_databaseSection);
  return m_database.ClearCachedTexture(url, cachedURL);
}

bool CTextureCache::ClearCachedTexture(int id, std::string &cachedURL)
{
  std::unique_lock lock(m_databaseSection);
  return m_database.ClearCachedTexture(id, cachedURL);
}

std::string CTextureCache::GetCacheFile(const std::string &url)
{
  auto crc = Crc32::ComputeFromLowerCase(url);
  std::string hex = StringUtils::Format("{:08x}", crc);
  std::string hash = StringUtils::Format("{}/{}", hex[0], hex.c_str());
  return hash;
}

std::string CTextureCache::GetCachedPath(const std::string &file)
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  return URIUtils::AddFileToFolder(profileManager->GetThumbnailsFolder(), file);
}

void CTextureCache::OnCachingComplete(bool success, CTextureCacheJob *job)
{
  if (success)
  {
    if (job->m_details.hashRevalidated)
      SetCachedTextureValid(job->m_url, job->m_details.updateable);
    else
      AddCachedTexture(job->m_url, job->m_details);
  }

  if (job->m_holdsProcessingClaim)
  { // remove from our processing list
    std::unique_lock lock(m_processingSection);
    std::set<std::string>::iterator i = m_processinglist.find(job->m_url);
    if (i != m_processinglist.end())
      m_processinglist.erase(i);
  }

  m_completeEvent.Set();
}

void CTextureCache::OnJobComplete(unsigned int jobID, bool success, CJob *job)
{
  if (strcmp(job->GetType(), CTextureCacheJob::JOB_TYPE_CACHE_IMAGE) == 0)
    OnCachingComplete(success, static_cast<CTextureCacheJob*>(job));
  return CJobQueue::OnJobComplete(jobID, success, job);
}

std::string CTextureCache::EnsureCachedFile(const std::string& image,
                                            const CTextureDetails& details,
                                            const std::string& cachedImage)
{
  if (details.file.empty() || CFile::Exists(cachedImage))
    return cachedImage;
  return CacheImage(image);
}

bool CTextureCache::Export(const std::string& image,
                           const std::string& destination,
                           bool overwrite,
                           UncachedImage uncached)
{
  CTextureDetails details;
  std::string cachedImage(GetCachedImage(image, details));
  if (cachedImage.empty())
  {
    // Not cached yet, so whether it is a .jpg or a .png is only known once it has been fetched
    if (uncached == UncachedImage::SKIP || (!overwrite && (CFile::Exists(destination + ".jpg") ||
                                                           CFile::Exists(destination + ".png"))))
      return false;

    // Art that isn't cached until shown is copied as it is from its source, rather than cached
    const IMAGE_FILES::CImageFileURL imageURL{image};
    if (std::vector<uint8_t> data; uncached == UncachedImage::COPY && !imageURL.IsSpecialImage() &&
                                   !imageURL.flipped &&
                                   CFile().LoadFile(imageURL.GetTargetFile(), data) > 0)
    {
      const CMime::EFileType type{CMime::GetFileTypeFromContent(
          {data.begin(), data.begin() + std::min<size_t>(data.size(), 8)})};
      if (type == CMime::FileTypeJpeg || type == CMime::FileTypePng)
      {
        const std::string dest{destination + (type == CMime::FileTypePng ? ".png" : ".jpg")};
        // As CFile::Copy() does: a single file export's tvshows/<title> folder exists only once art
        // is written to it
        if (URIUtils::IsHD(dest))
          CDirectory::Create(URIUtils::GetDirectory(dest));
        if (CFile file; file.OpenForWrite(dest, true))
        {
          // A write can be short, as CFile::Copy() allows for
          size_t written{0};
          while (written < data.size())
          {
            const ssize_t count{file.Write(data.data() + written, data.size() - written)};
            if (count <= 0)
              break;
            written += static_cast<size_t>(count);
          }
          if (written == data.size())
            return true;
        }
        // As CFile::Copy() does, so a later export doesn't take a partial file for a written one
        CFile::Delete(dest);
        CLog::Log(LOGERROR, "{} failed exporting '{}' to '{}'", __FUNCTION__,
                  CURL::GetRedacted(imageURL.GetTargetFile()), dest);
        return false;
      }
    }

    // Art a scan caches is cached here too, and generated or flipped art, or another type, is
    // converted by it
    cachedImage = CacheImage(image);
  }
  if (!cachedImage.empty())
  {
    std::string dest = destination + URIUtils::GetExtension(cachedImage);
    if (overwrite || !CFile::Exists(dest))
    {
      const std::string staleImage{cachedImage};
      cachedImage = EnsureCachedFile(image, details, cachedImage);
      // Cached again, the image may have changed type
      if (!cachedImage.empty() && cachedImage != staleImage)
      {
        dest = destination + URIUtils::GetExtension(cachedImage);
        if (!overwrite && CFile::Exists(dest))
          return false;
      }
      if (!cachedImage.empty() && CFile::Copy(cachedImage, dest))
        return true;
      CLog::Log(LOGERROR, "{} failed exporting '{}' to '{}'", __FUNCTION__,
                CURL::GetRedacted(IMAGE_FILES::CImageFileURL(image).GetTargetFile()), dest);
    }
  }
  return false;
}

bool CTextureCache::Export(const std::string &image, const std::string &destination)
{
  CTextureDetails details;
  std::string cachedImage(GetCachedImage(image, details));
  if (!cachedImage.empty())
  {
    cachedImage = EnsureCachedFile(image, details, cachedImage);
    if (!cachedImage.empty() && CFile::Copy(cachedImage, destination))
      return true;
    CLog::Log(LOGERROR, "{} failed exporting '{}' to '{}'", __FUNCTION__,
              CURL::GetRedacted(IMAGE_FILES::CImageFileURL(image).GetTargetFile()), destination);
  }
  return false;
}

bool CTextureCache::CleanAllUnusedImages()
{
  if (m_cleaningInProgress.test_and_set())
    return false;

  auto progress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(
      WINDOW_DIALOG_PROGRESS);
  if (progress)
  {
    progress->SetHeading(CVariant{14281}); //"Clean image cache"
    progress->SetText(CVariant{313}); //"Cleaning database"
    progress->SetPercentage(0);
    progress->Open();
    progress->ShowProgressBar(true);
  }

  // Shared with the job rather than stack: cancellation can report the queue
  // idle while the job is still running, so nothing the job writes may live
  // on this stack.
  auto success = std::make_shared<std::atomic<bool>>(false);
  CJobQueue queue;
  queue.Submit([this, progress, success]() { *success = CleanAllUnusedImagesJob(progress); });

  // Wait for the job itself rather than the dialog, which can close or be
  // absent while the clean is still running, pumping the GUI so it stays
  // responsive.
  while (!queue.WaitForCompletion(10ms))
  {
    if (progress)
      progress->ProcessRenderLoop();
  }

  if (progress)
    progress->Close();

  m_cleaningInProgress.clear();
  return success->load();
}

bool CTextureCache::CleanAllUnusedImagesJob(CGUIDialogProgress* progress)
{
  auto cleaner = IMAGE_FILES::CImageCacheCleaner::Create();
  if (!cleaner)
    return false;

  const unsigned int cleanAmount = 1000000;
  const auto result = cleaner->ScanOldestCache(cleanAmount);
  if (progress && progress->IsCanceled())
    return false;

  const auto total = result.imagesToClean.size();
  unsigned int current = 0;
  for (const auto& image : result.imagesToClean)
  {
    ClearCachedImage(image);
    if (progress)
    {
      if (progress->IsCanceled())
        return false;
      int percentage = static_cast<unsigned long long>(current) * 100 / total;
      if (progress->GetPercentage() != percentage)
      {
        progress->SetPercentage(percentage);
        progress->Progress();
      }
      current++;
    }
  }

  return true;
}

void CTextureCache::CleanTimer()
{
  if (IsSleeping())
  {
    CLog::LogF(LOGDEBUG, "Texture cleanup postponed. System is sleeping.");
    m_cleanTimer.RestartAsync(1h);
    return;
  }

  Submit(
      [this]()
      {
        std::chrono::milliseconds next = 1h;
        if (!m_cleaningInProgress.test_and_set())
        {
          next = ScanOldestCache();
          m_cleaningInProgress.clear();
        }
        m_cleanTimer.Stop(true);
        m_cleanTimer.Start(next);
      });
}

std::chrono::milliseconds CTextureCache::ScanOldestCache()
{
  auto cleaner = IMAGE_FILES::CImageCacheCleaner::Create();
  if (!cleaner)
    return std::chrono::hours(1);

  const unsigned int cleanAmount = 1000;
  const auto result = cleaner->ScanOldestCache(cleanAmount);

  // Something may have come to refer to one of these since the scan looked, a scan adding artwork
  // being the obvious way, and removing it then would only have it fetched again
  const auto usedSince = cleaner->GetUsedImages(result.imagesToClean);
  const std::unordered_set<std::string_view> usedSinceSet(usedSince.begin(), usedSince.end());
  for (const auto& image : result.imagesToClean)
  {
    if (!usedSinceSet.contains(image))
      ClearCachedImage(image);
  }

  // update in the next 6 - 48 hours depending on number of items processed
  const auto minTime = 6;
  const auto maxTime = 24;
  const auto zeroItemTime = 48;
  const unsigned int next =
      result.processedCount == 0
          ? zeroItemTime
          : minTime + (maxTime - minTime) *
                          (1 - (static_cast<float>(result.processedCount) / cleanAmount));
  CLog::LogF(LOGDEBUG, "scheduling the next image cache cleaning in {} hours", next);
  return std::chrono::hours(next);
}
