/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TextureCacheJob.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "TextureDatabase.h"
#include "URL.h"
#include "commons/ilog.h"
#include "filesystem/File.h"
#include "filesystem/IDirectory.h"
#include "guilib/Texture.h"
#include "imagefiles/ImageFileURL.h"
#include "imagefiles/SpecialImageLoaderFactory.h"
#include "pictures/Picture.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/Mime.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cstring>

#include "PlatformDefs.h"

CTextureCacheJob::CTextureCacheJob(const std::string& url,
                                   const CTextureDetails& oldDetails,
                                   const std::string& knownHash)
  : m_url(url),
    m_oldDetails(oldDetails),
    m_knownHash(knownHash),
    m_cachePath(CTextureCache::GetCacheFile(m_url))
{
}

bool CTextureCacheJob::HasCachedFile() const
{
  return !m_oldDetails.file.empty() &&
         XFILE::CFile::Exists(CTextureCache::GetCachedPath(m_oldDetails.file));
}

CTextureCacheJob::~CTextureCacheJob() = default;

bool CTextureCacheJob::Equals(const CJob* job) const
{
  if (strcmp(job->GetType(), GetType()) != 0)
    return false;

  return static_cast<const CTextureCacheJob*>(job)->m_cachePath == m_cachePath;
}

bool CTextureCacheJob::DoWork()
{
  if (ShouldCancel(0, 0))
    return false;

  // check whether we need cache the job anyway
  bool needsRecaching = false;
  std::string path(CServiceBroker::GetTextureCache()->CheckCachedImage(m_url, needsRecaching));
  // A cached copy whose file has gone is cached again. An image that is its own copy is not
  if (!path.empty() && !needsRecaching && (path == m_url || XFILE::CFile::Exists(path)))
    return false;

  m_holdsProcessingClaim = CServiceBroker::GetTextureCache()->StartCacheImage(m_url);
  if (m_holdsProcessingClaim)
    return CacheTexture();

  return false;
}

namespace
{
// Most PVR images use "type" to signify 'ownership' of basic images for easy
// cache cleaning, rather than special generated images
bool IsPVROwnedImage(const std::string& specialType)
{
  return specialType == "pvrchannel_radio" || specialType == "pvrchannel_tv" ||
         specialType == "pvrprovider" || specialType == "pvrrecording" ||
         StringUtils::StartsWith(specialType, "epgtag_");
}

// special generated images and images served via HTTP should not be regularly checked for changes
bool ShouldCheckForChanges(const std::string& specialType, const std::string& url)
{
  const bool isSpecialImage = !specialType.empty() && !IsPVROwnedImage(specialType);
  if (isSpecialImage)
    return false;

  const bool isHTTP =
      StringUtils::StartsWith(url, "http://") || StringUtils::StartsWith(url, "https://");
  return !isHTTP;
}
} // namespace

bool CTextureCacheJob::IsCheckedForChanges(const std::string& url)
{
  const IMAGE_FILES::CImageFileURL imageURL{url};
  return ShouldCheckForChanges(imageURL.GetSpecialType(), imageURL.GetTargetFile());
}

bool CTextureCacheJob::CacheTexture()
{
  IMAGE_FILES::CImageFileURL imageURL{m_url};

  const auto& image = imageURL.GetTargetFile();
  m_details.updateable = ShouldCheckForChanges(imageURL.GetSpecialType(), image);

  if (m_details.updateable)
  {
    // generate the hash, unless the caller already knows it (saves a file stat)
    m_details.hash = m_knownHash.empty() ? GetImageHashFromStat(image) : m_knownHash;
    if (m_details.hash.empty())
      return false;

    // Unchanged, so the copy already in the cache stands - as long as it is still there
    if (m_details.hash == m_oldDetails.hash && HasCachedFile())
    {
      m_details.hashRevalidated = true;
      return true;
    }
  }

  // CPicture::CacheTexture() will not write out more than imageres/fanartres, so decoding or
  // holding anything above that ceiling is memory spent on pixels that are discarded
  const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const unsigned int maxHeight =
      std::max(advancedSettings->m_imageRes, advancedSettings->m_fanartRes);
  const unsigned int maxWidth = maxHeight * 16 / 9;

  std::unique_ptr<CTexture> texture = LoadImage(imageURL, maxWidth, maxHeight);
  if (texture)
  {
    if (texture->HasAlpha())
      m_details.file = m_cachePath + ".png";
    else
      m_details.file = m_cachePath + ".jpg";

    CLog::Log(LOGDEBUG,
              "{} image '{}' to '{}':", m_oldDetails.hash.empty() ? "Caching" : "Recaching",
              CURL::GetRedacted(image), m_details.file);

    unsigned int cached_width = 0;
    unsigned int cached_height = 0;
    if (CPicture::CacheTexture(texture.get(), cached_width, cached_height,
                               CTextureCache::GetCachedPath(m_details.file)))
    {
      m_details.width = cached_width;
      m_details.height = cached_height;
      return true;
    }
  }
  return false;
}

bool CTextureCacheJob::ResizeTexture(const std::string& url,
                                     unsigned int height,
                                     unsigned int width,
                                     CPictureScalingAlgorithm::Algorithm scalingAlgorithm,
                                     uint8_t*& result,
                                     size_t& result_size)
{
  result = NULL;
  result_size = 0;

  const IMAGE_FILES::CImageFileURL imageURL{url};
  const auto& image = imageURL.GetTargetFile();
  if (image.empty())
    return false;

  std::unique_ptr<CTexture> texture = LoadImage(imageURL, 0, 0);
  if (texture == NULL)
    return false;

  bool success = CPicture::ResizeTexture(image, texture.get(), width, height, result, result_size,
                                         scalingAlgorithm);

  return success;
}

bool CTextureCacheJob::MayBeAnImage(const std::string& mimeType)
{
  return StringUtils::StartsWithNoCase(mimeType, "image/") ||
         StringUtils::EqualsNoCase(mimeType, "application/octet-stream");
}

std::unique_ptr<CTexture> CTextureCacheJob::LoadImage(const IMAGE_FILES::CImageFileURL& imageURL,
                                                      unsigned int maxWidth,
                                                      unsigned int maxHeight)
{
  if (imageURL.IsSpecialImage() && !IsPVROwnedImage(imageURL.GetSpecialType()))
  {
    // The target of a generated image is a media file or a folder, not a picture
    IMAGE_FILES::CSpecialImageLoaderFactory specialImageLoader{};
    return specialImageLoader.Load(imageURL);
  }

  // Validate file URL to see if it is an image
  CFileItem file(imageURL.GetTargetFile(), false);

  // An extension naming an image type says what asking the source would, so take it from there
  // and save a round trip. Anything else - a dynamic page, no extension at all - still asks.
  const std::string namedType{file.IsPicture() ? CMime::GetMimeType(file) : ""};
  file.SetMimeType(namedType);
  file.FillInMimeType();

  if (!(file.IsPicture() && !(file.IsZIP() || file.IsRAR() || file.IsCBR() || file.IsCBZ())) &&
      !MayBeAnImage(file.GetMimeType())) // ignore non-pictures
  {
    return {};
  }

  auto texture = CTexture::LoadFromFile(imageURL.GetTargetFile(), maxWidth, maxHeight,
                                        CAspectRatio::KEEP, file.GetMimeType());
  if (!texture && !namedType.empty())
  {
    // The extension named a type that couldn't be read, so the source may be serving another and
    // only it knows which. It may equally not be an image at all, in which case there is nothing
    // to try again with.
    file.SetMimeType("");
    file.FillInMimeType();
    if (MayBeAnImage(file.GetMimeType()))
    {
      texture = CTexture::LoadFromFile(imageURL.GetTargetFile(), maxWidth, maxHeight,
                                       CAspectRatio::KEEP, file.GetMimeType());
    }
  }
  if (!texture)
    return {};

  // EXIF bits are interpreted as: <flipXY><flipY*flipX><flipX>
  // where to undo the operation we apply them in reverse order <flipX>*<flipY*flipX>*<flipXY>
  // When flipped we have an additional <flipX> on the left, which is equivalent to toggling the last bit
  if (imageURL.flipped)
    texture->SetOrientation(texture->GetOrientation() ^ 1);

  return texture;
}

std::string CTextureCacheJob::FormatImageHash(int64_t modificationTime, int64_t size)
{
  if (modificationTime == 0 && size == 0)
    return "";

  return StringUtils::Format("d{}s{}", modificationTime, size);
}

std::string CTextureCacheJob::GetImageHash(const CFileItem& listedFile)
{
  // The raw values the listing carried, rather than the item's date/time (UTC conversion -> DST issues)
  int64_t modificationTime{listedFile.GetProperty(XFILE::DIR_PROPERTY_STAT_MTIME).asInteger(0)};
  if (modificationTime == 0)
    modificationTime = listedFile.GetProperty(XFILE::DIR_PROPERTY_STAT_CTIME).asInteger(0);

  // Not every VFS layer fills these in. Without a time the size alone would not match a stat-based
  // hash, so say nothing is known and let the file be stat'ed as usual
  if (modificationTime == 0)
    return "";

  return FormatImageHash(modificationTime, listedFile.GetSize());
}

std::string CTextureCacheJob::GetImageHashFromStat(const std::string& url)
{
  // silently ignore - we cannot stat these
  // in the case of upnp thumbs are/should be provided when filling the directory list, there's no reason to stat all object ids
  if (URIUtils::IsProtocol(url, "addons") || URIUtils::IsProtocol(url, "plugin") ||
      URIUtils::IsProtocol(url, "upnp"))
    return "";

  struct __stat64 st;
  if (XFILE::CFile::Stat(url, &st) == 0)
  {
    int64_t time = st.st_mtime;
    if (!time)
      time = st.st_ctime;

    if (const std::string hash{FormatImageHash(time, st.st_size)}; !hash.empty())
      return hash;

    // the image exists but we couldn't determine the mtime/ctime and/or size
    // so set an obviously bad hash
    return "BADHASH";
  }

  CLog::Log(LOGDEBUG, "{} - unable to stat url {}", __FUNCTION__, CURL::GetRedacted(url));
  return "";
}

CTextureUseCountJob::CTextureUseCountJob(const std::vector<CTextureDetails> &textures) : m_textures(textures)
{
}

bool CTextureUseCountJob::Equals(const CJob* job) const
{
  if (strcmp(job->GetType(),GetType()) == 0)
  {
    const CTextureUseCountJob* useJob = dynamic_cast<const CTextureUseCountJob*>(job);
    if (useJob && useJob->m_textures == m_textures)
      return true;
  }
  return false;
}

bool CTextureUseCountJob::DoWork()
{
  CTextureDatabase db;
  if (db.Open())
  {
    db.BeginTransaction();
    for (std::vector<CTextureDetails>::const_iterator i = m_textures.begin(); i != m_textures.end(); ++i)
      db.IncrementUseCount(*i);
    db.CommitTransaction();
  }
  return true;
}
