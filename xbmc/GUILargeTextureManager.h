/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/AspectRatio.h"
#include "guilib/TextureManager.h"
#include "jobs/Job.h"
#include "jobs/JobQueue.h"
#include "threads/CriticalSection.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

class CTexture;

/*!
 \ingroup textures,jobs
 \brief Image loader job class

 Used by the CGUILargeTextureManager to perform asynchronous loading of textures.

 \sa CGUILargeTextureManager and CJob
 */
class CImageLoader : public CJob
{
public:
  CImageLoader(const std::string& path,
               unsigned int targetWidth,
               unsigned int targetHeight,
               CAspectRatio::AspectRatio aspectRatio,
               bool mipmap,
               const bool useCache,
               const bool decodeVideo = false);
  ~CImageLoader() override;

  /*!
   \brief Work function that loads in a particular image.
   */
  bool DoWork() override;

  /*!
   \brief Whether the image has yet to be decoded from a video, which takes a loader made with
   decodeVideo.
   */
  bool NeedsVideoDecode() const { return m_needsVideoDecode; }

  bool          m_use_cache; ///< Whether or not to use any caching with this image
  std::string    m_path; ///< path of image to load
  std::unique_ptr<CTexture> m_texture; ///< Texture object to load the image into \sa CTexture.

private:
  unsigned int m_targetWidth; ///< target width of the image
  unsigned int m_targetHeight; ///< target height of the image
  CAspectRatio::AspectRatio m_aspectRatio; ///< aspect ratio mode of the image
  bool m_mipmap; ///< whether to generate mipmaps for the image
  bool m_decodeVideo; ///< whether to decode a video for an image that isn't cached
  bool m_needsVideoDecode{false};
};

/*!
 \ingroup textures
 \brief Background texture loading manager

 Used to load textures for the user interface asynchronously, allowing fluid framerates
 while background loading textures.

 \sa CJobQueue, CGUITexture
 */
class CGUILargeTextureManager
{
public:
  CGUILargeTextureManager();
  ~CGUILargeTextureManager();

  /*!
   \brief Request a texture to be loaded in the background.

   Loaded textures are reference counted, hence this call may immediately return with the texture
   object filled if the texture has been previously loaded, else will return with an empty texture
   object if it is being loaded. A zero target size keeps the image's own size on that side, and
   with no target size the image loads at screen size, unless the aspect ratio is center.

   \param path path of the image to load.
   \param texture texture object to hold the resulting texture
   \param width target width of the image.
   \param height target height of the image.
   \param mipmap whether to generate mipmaps, for smooth downscaling.
   \param firstRequest true if this is the first time we are requesting this texture
   \param useCache whether to load from image cache.
   \return true if the image exists, else false.
   \sa CGUITextureArray and CGUITexture
   */
  bool GetImage(const std::string& path,
                CTextureArray& texture,
                unsigned int width,
                unsigned int height,
                CAspectRatio::AspectRatio aspectRatio,
                bool mipmap,
                bool firstRequest,
                bool useCache = true);

  /*!
   \brief Request a texture to be unloaded.

   When textures are finished with, this function should be called.  This decrements the texture's
   reference count, and schedules it to be unloaded once the reference count reaches zero.  If the
   texture is still queued for loading, or is in the process of loading, the image load is cancelled.

   \param path path of the image to release.
   \param width target width of the image to release.
   \param height target height of the image to release.
   \param mipmap whether the image to release has mipmaps.
   \param immediately if set true the image is immediately unloaded once its reference count reaches zero
                      rather than being unloaded after a delay.
   */
  void ReleaseImage(const std::string& path,
                    unsigned int width,
                    unsigned int height,
                    CAspectRatio::AspectRatio aspectRatio,
                    bool mipmap,
                    bool immediately = false);

  /*!
   \brief Cleanup images that are no longer in use.

   Loaded textures are reference counted, and upon reaching reference count 0 through ReleaseImage()
   they are flagged as unused with the current time.  After a delay they may be unloaded, hence
   CleanupUnusedImages() should be called periodically to ensure this occurs.

   \param immediately set to true to cleanup images regardless of whether the delay has passed
   */
  void CleanupUnusedImages(bool immediately = false);

  /*!
   \brief Get the largest loaded decode of an image, to draw while another size loads.
   \param path path of the image.
   \param aspectRatio aspect ratio mode of the control that will draw it.
   \param texture texture object to hold the decode.
   \return true if a decode was found, else false.
   */
  bool GetInterimImage(const std::string& path,
                       CAspectRatio::AspectRatio aspectRatio,
                       CTextureArray& texture);

private:
  class CLargeTexture
  {
  public:
    explicit CLargeTexture(const std::string& path,
                           unsigned int targetWidth,
                           unsigned int targetHeight,
                           CAspectRatio::AspectRatio aspectRatio,
                           bool mipmap);
    virtual ~CLargeTexture();

    void AddRef();
    bool DecrRef(bool deleteImmediately);
    bool DeleteIfRequired(bool deleteImmediately = false);
    void SetTexture(std::unique_ptr<CTexture> texture);
    void ShareTexture(const CTextureArray& texture) { m_texture = texture; }

    const std::string& GetPath() const { return m_path; }
    const CTextureArray& GetTexture() const { return m_texture; }
    unsigned int GetTargetWidth() const { return m_targetWidth; }
    unsigned int GetTargetHeight() const { return m_targetHeight; }
    CAspectRatio::AspectRatio GetAspectRatio() const { return m_aspectRatio; }
    bool GetMipmap() const { return m_mipmap; }

  private:
    static const unsigned int TIME_TO_DELETE = 2000;

    unsigned int m_refCount;
    std::string m_path;
    CTextureArray m_texture;
    unsigned int m_targetWidth;
    unsigned int m_targetHeight;
    CAspectRatio::AspectRatio m_aspectRatio;
    bool m_mipmap;
    unsigned int m_timeToDelete;
  };

  void QueueImage(const std::string& path,
                  unsigned int width,
                  unsigned int height,
                  CAspectRatio::AspectRatio aspectRatio,
                  bool mipmap,
                  bool useCache = true);

  //! Reports its loaders to the manager
  class CLoaderQueue : public CJobQueue
  {
  public:
    CLoaderQueue(CGUILargeTextureManager& manager, unsigned int jobsAtOnce)
      : CJobQueue(false, jobsAtOnce, CJob::PRIORITY_NORMAL),
        m_manager(manager)
    {
    }
    void OnJobComplete(unsigned int jobID, bool success, CJob* job) override;

  private:
    CGUILargeTextureManager& m_manager;
  };

  /*!
   \brief Transfer the texture of a finished loader to our allocated texture list, or queue the
   video decode that the image needs first.
   */
  void OnLoaderComplete(CImageLoader* loader);

  std::vector<std::pair<const CImageLoader*, CLargeTexture*>> m_queued;
  std::vector<CLargeTexture *> m_allocated;
  typedef std::vector<CLargeTexture *>::iterator listIterator;
  typedef std::vector<std::pair<const CImageLoader*, CLargeTexture*>>::iterator queueIterator;

  CCriticalSection m_listSection;

  CLoaderQueue m_loaders;
  CLoaderQueue m_videoDecoder; ///< decodes one video at a time
};

