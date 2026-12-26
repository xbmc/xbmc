/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "TextureCacheJob.h"
#include "TextureDatabase.h"
#include "guilib/AspectRatio.h"
#include "jobs/JobQueue.h"
#include "powermanagement/PowerState.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Timer.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

class CGUIDialogProgress;
class CJob;
class CURL;
class CTexture;

/*!
 \ingroup textures
 \brief Texture cache class for handling the caching of images.

 Manages the caching of images for use as control textures. Images are cached
 both as originals (direct copies) and as .dds textures for fast loading. Images
 may be periodically checked for updates and may be purged from the cache if
 unused for a set period of time.

 */
class CTextureCache : public CJobQueue, public CPowerState
{
public:
  CTextureCache();
  ~CTextureCache() override;

  /*! \brief Initialize the texture cache
   */
  void Initialize();

  /*! \brief Deinitialize the texture cache
   */
  void Deinitialize();

  /*! \brief Check whether we already have this image cached

   Check and return URL to cached image if it exists; If not, return empty string.
   If the image is cached, return URL (for original image or .dds version if requested)

   \param image url of the image to check
   \param needsRecaching [out] whether the image needs recaching.
   \return cached url of this image
   \sa GetCachedImage
   */
  std::string CheckCachedImage(const std::string &image, bool &needsRecaching);

  /*! \brief Cache image (if required) using a background job

   Checks firstly whether an image is already cached, and return URL if so [see CheckCacheImage]
   If the image is not yet in the database, a background job is started to
   cache the image and add to the database [see CTextureCacheJob]

   \param image url of the image to cache
   \param knownHash hash of the source file, if the caller already knows it. The listing that found
                    the image carries what the hash is made of, so a caller working from one can
                    save the job a stat (see CTextureCacheJob::GetImageHash())
   \sa CacheImage
   */
  void BackgroundCacheImage(const std::string& image, const std::string& knownHash = "");

  //! \brief An image to cache, with the hash of its source file if the caller knows it
  struct ImageToCache
  {
    std::string url;
    std::string knownHash;
  };

  /*! \brief Cache images in the background as BackgroundCacheImage() does, but a few at a time,
   behind the images it is handed meanwhile, and not while anything holds them back

   For the art a scan collects to cache once it is done. Handed on all at once, it would keep
   images the library's browsing asks for waiting behind it, and keep caching busy into the next
   scan, which it would compete with for the cpu. Images handed on are let finish when something
   holds back the rest.

   \param images the images to cache, after those already waiting here
   \sa CHoldDeferredImages
   */
  void DeferCacheImages(std::vector<ImageToCache> images);

  /*! \brief Holds back the images handed to DeferCacheImages(), until it, and anything else
   holding them back, has gone, as a scan does while it runs
   */
  class CHoldDeferredImages
  {
  public:
    //! \param cache the cache to hold the images of. Nothing is held where there is none.
    explicit CHoldDeferredImages(std::shared_ptr<CTextureCache> cache);
    ~CHoldDeferredImages();
    CHoldDeferredImages(const CHoldDeferredImages&) = delete;
    CHoldDeferredImages& operator=(const CHoldDeferredImages&) = delete;

  private:
    std::shared_ptr<CTextureCache> m_cache;
  };

  /*! \brief Whether images handed to BackgroundCacheImage() or DeferCacheImages() are still
   waiting to be cached, or being cached. While pausable jobs are paused, as they are during
   playback, those waiting stay so, as deferred ones do while held back.
   \sa BackgroundCacheImage
   */
  bool IsCaching() const;

  /*! \brief Updates the in-process list.

   Inserts the image url into the currently processing list 
   to avoid 2 jobs being processed at once

   \param image url of the image to start processing
   \return true if list updated, false otherwise
   \sa CacheImage
   */
  bool StartCacheImage(const std::string& image);

  /*! \brief Cache an image to image cache, optionally return the texture

   Caches the given image, returning the texture if the caller wants it.

   \param image url of the image to cache
   \param texture [out] the loaded image
   \param details [out] details of the cached image
   \param idealWidth the ideal width of the returned texture (defaults to 0, no ideal width). Only matters if texture is not null.
   \param idealHeight the ideal height of the returned texture (defaults to 0, no ideal height). Only matters if texture is not null.
   \param aspectRatio the aspect ratio mode of the texture (defaults to "center"). Only matters if texture is not null.
   \param knownHash hash of the source file, in the form CTextureCacheJob::GetImageHash() produces, if known.
   \return cached url of this image
   \sa CTextureCacheJob::CacheTexture
   */
  std::string CacheImage(const std::string& image,
                         std::unique_ptr<CTexture>* texture = nullptr,
                         CTextureDetails* details = nullptr,
                         unsigned int idealWidth = 0,
                         unsigned int idealHeight = 0,
                         CAspectRatio::AspectRatio aspectRatio = CAspectRatio::CENTER,
                         const std::string& knownHash = "");

  /*! \brief Cache an image to image cache if not already cached, returning the image details.
   \param image url of the image to cache.
   \param details [out] the image details.
   \return true if the image is in the cache, false otherwise.
   \sa CTextureCacheJob::CacheTexture
   */
  bool CacheImage(const std::string &image, CTextureDetails &details);

  /*! \brief Cache an image whose source file hash the caller already knows

   Saves the texture cache stat'ing the file to build that hash itself

   \param image url of the image to cache
   \param knownHash hash of the source file, in the form CTextureCacheJob::GetImageHash() produces.
          Pass empty to have it determined as usual.
   \return cached url of this image
   \sa CTextureCacheJob::CacheTexture
   */
  std::string CacheImage(const std::string& image, const std::string& knownHash);

  /*! \brief Check whether an image is in the cache
   Note: If the image url won't normally be cached (eg a skin image) this function will return false.
   \param image url of the image
   \return true if the image is cached, false otherwise
   \sa ClearCachedImage
   */
  bool HasCachedImage(const std::string &image);

  /*! \brief clear the cached version of the given image
   \param image url of the image
   \sa GetCachedImage
   */
  void ClearCachedImage(const std::string &image, bool deleteSource = false);

  /*! \brief clear the cached version of the image with given id
   \param textureID id of the image
   \sa GetCachedImage
   */
  bool ClearCachedImage(int textureID);

  /*! \brief retrieve a cache file (relative to the cache path) to associate with the given image, excluding extension
   Use GetCachedPath(GetCacheFile(url)+extension) for the full path to the file.
   \param url location of the image
   \return a "unique" filename for the associated cache file, excluding extension
   */
  static std::string GetCacheFile(const std::string &url);

  /*! \brief retrieve the full path of the given cached file
   \param file name of the file
   \return full path of the cached file
   */
  static std::string GetCachedPath(const std::string &file);

  /*! \brief Add this image to the database
   Thread-safe wrapper of CTextureDatabase::AddCachedTexture
   \param image url of the original image
   \param details the texture details to add
   \return true if we successfully added to the database, false otherwise.
   */
  bool AddCachedTexture(const std::string &image, const CTextureDetails &details);

  //! \brief What Export() does with an image not cached yet
  enum class UncachedImage
  {
    SKIP, //!< leave it out of the export
    COPY, //!< copy it from its source, as it is where it is a .jpg or a .png, else cache it
    CACHE, //!< cache it, as art a scan caches, and export the cached copy
  };

  /*! \brief Export a (possibly) cached image to a file
   \param image url of the original image
   \param destination url of the destination image, excluding extension.
   \param overwrite whether to overwrite the destination if it exists (TODO: Defaults to false)
   \param uncached what to do with an image not cached yet
   \return true if we successfully exported the file, false otherwise.
   */
  bool Export(const std::string& image,
              const std::string& destination,
              bool overwrite,
              UncachedImage uncached = UncachedImage::SKIP);
  bool Export(const std::string &image, const std::string &destination); //! @todo BACKWARD COMPATIBILITY FOR MUSIC THUMBS

  bool CleanAllUnusedImages();

private:
  // private construction, and no assignments; use the provided singleton methods
  CTextureCache(const CTextureCache&) = delete;
  CTextureCache const& operator=(CTextureCache const&) = delete;

  /*! \brief Runs the caching jobs, apart from this object's own queue

   The cleanup timer's job shares that one, and takes the images it is about to remove as unused
   before deleting them. Letting a caching job run alongside it would allow one of those to be
   written between the two, and then deleted.
   */
  class CCachingQueue final : public CJobQueue
  {
  public:
    explicit CCachingQueue(CTextureCache& cache);
    //! \brief Queue an image to cache, counted among those queued since the queue was last empty
    void Queue(CJob* job);
    void OnJobComplete(unsigned int jobID, bool success, CJob* job) override;
    //! \brief Whether an image is waiting for one of those being cached to finish
    bool HasWaiting() const { return !QueueEmpty(); }

  private:
    CTextureCache& m_cache;
    //! The images handled since the queue was last empty, and since when, so that a backlog, as a
    //! scan leaves, logs how long it took once it is handled. One whose queue runs empty in between,
    //! as while images cached already are passed over, is counted in parts, and a part of fewer than
    //! BACKLOG_LOGGED isn't logged.
    std::mutex m_backlogLock;
    size_t m_backlog{0};
    std::chrono::steady_clock::time_point m_backlogSince;
  };

  CCachingQueue m_cachingQueue{*this};

  /*! \brief Hand deferred images on to be cached, unless something holds them back, as long as
   none is waiting for one being cached to finish: one is kept waiting, ready as one finishes
   \sa DeferCacheImages
   */
  void FeedDeferredImages();

  //! \brief The job that caches an image, or none where it is cached already
  std::unique_ptr<CTextureCacheJob> MakeCacheJob(const std::string& url,
                                                 const std::string& knownHash);

  mutable CCriticalSection m_deferredSection;
  std::deque<ImageToCache> m_deferredImages; //!< not handed on yet
  unsigned int m_deferredHolds{0}; //!< how many CHoldDeferredImages there are
  bool m_feeding{false}; //!< whether a thread is handing deferred images on
  //! Counts Deinitialize()'s calls, so that an image looked up before one isn't queued after it
  unsigned int m_deinitialized{0};

  /*! \brief Check if the given image is a cached image
   \param image url of the image
   \return true if this is a cached image, false otherwise.
   */
  bool IsCachedImage(const std::string &image) const;

  /*! \brief retrieve the cached version of the given image (if it exists)
   \param image url of the image
   \param details [out] the details of the texture.
   \param trackUsage whether this call should track usage of the image (defaults to false)
   \return cached url of this image, empty if none exists
   \sa ClearCachedImage, CTextureDetails
   */
  std::string GetCachedImage(const std::string &image, CTextureDetails &details, bool trackUsage = false);

  /*! \brief Cache an image again where the database knows it but its cached file has gone
   An image that is its own cached copy has no row, and is returned as it is.
   \param image url of the image
   \param details the details GetCachedImage() found for the image
   \param cachedImage the cached url GetCachedImage() returned for the image
   \return cached url of this image, empty if it couldn't be cached again
   */
  std::string EnsureCachedFile(const std::string& image,
                               const CTextureDetails& details,
                               const std::string& cachedImage);

  /*! \brief Get an image from the database
   Thread-safe wrapper of CTextureDatabase::GetCachedTexture
   \param url url of the original image
   \param details [out] texture details from the database (if available)
   \return true if we have a cached version of this image, false otherwise.
   */
  bool GetCachedTexture(const std::string &url, CTextureDetails &details);

  /*! \brief Clear an image from the database
   Thread-safe wrapper of CTextureDatabase::ClearCachedTexture
   \param url url of the original image
   \param cacheFile [out] url of the cached original (if available)
   \return true if we had a cached version of this image, false otherwise.
   */
  bool ClearCachedTexture(const std::string &url, std::string &cacheFile);
  bool ClearCachedTexture(int textureID, std::string &cacheFile);

  /*! \brief Increment the use count of a texture
   Stores locally before calling CTextureDatabase::IncrementUseCount via a CUseCountJob
   \sa CUseCountJob, CTextureDatabase::IncrementUseCount
   */
  void IncrementUseCount(const CTextureDetails &details);

  /*! \brief Set a previously cached texture as valid in the database
   Thread-safe wrapper of CTextureDatabase::SetCachedTextureValid
   \param url url of the original image
   \param updateable whether this image should be checked for updates
   \return true if successful, false otherwise.
   */
  bool SetCachedTextureValid(const std::string &url, bool updateable);

  void OnJobComplete(unsigned int jobID, bool success, CJob *job) override;

  /*! \brief Called when a caching job has completed.
   Removes the job from our processing list, updates the database
   and fires a DDS job if appropriate.
   \param success whether the job was successful.
   \param job the caching job.
   */
  void OnCachingComplete(bool success, CTextureCacheJob *job);

  void CleanTimer();
  std::chrono::milliseconds ScanOldestCache();
  bool CleanAllUnusedImagesJob(CGUIDialogProgress* progress);

  std::atomic_flag m_cleaningInProgress;
  CTimer m_cleanTimer;
  CCriticalSection m_databaseSection;
  CTextureDatabase m_database;
  std::set<std::string> m_processinglist; ///< currently processing list to avoid 2 jobs being processed at once
  CCriticalSection     m_processingSection;
  CEvent               m_completeEvent; ///< Set whenever a job has finished
  std::vector<CTextureDetails> m_useCounts; ///< Use count tracking
  CCriticalSection             m_useCountSection;
};

