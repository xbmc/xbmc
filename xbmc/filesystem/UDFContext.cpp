/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "UDFContext.h"

#include "URL.h"
#include "threads/CriticalSection.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <atomic>
#include <map>
#include <mutex>
#include <utility>

#include <udfread/udfread.h>

using namespace XFILE;

namespace
{
CCriticalSection g_mountLock;

//! Volumes currently mounted, so that concurrent readers of one image share a single mount
std::map<std::string, std::weak_ptr<CUDFContext>, std::less<>> g_mounts;

//! Volumes mounted so far
std::atomic<size_t> g_mountsMade{0};

//! An image some CUDFKeep guards: how many, and its volume once something has mounted it
struct Kept
{
  size_t guards{0};
  std::shared_ptr<CUDFContext> volume;
};

//! The images guarded by a CUDFKeep, by path
std::map<std::string, Kept, std::less<>> g_kept;

//! Keep a volume mounted if its image is guarded. Called with g_mountLock held.
void Keep(const std::string& image, const std::shared_ptr<CUDFContext>& volume)
{
  if (const auto it{g_kept.find(image)}; it != g_kept.end() && !it->second.volume)
    it->second.volume = volume;
}

//! The image a path is on or is: of a udf:// URL, of a bluray:// URL of an image, or a disc image
std::string ImageOf(const std::string& path)
{
  const CURL url{path};
  if (url.IsProtocol("udf"))
    return url.GetHostName();
  if (url.IsProtocol("bluray"))
    return ImageOf(url.GetHostName());
  if (URIUtils::IsDiscImage(path))
    return path;
  return {};
}
} // namespace

CUDFContext::~CUDFContext()
{
  if (m_udf)
    udfread_close(m_udf); // Closes the block input too
}

bool CUDFContext::Mount(const std::string& image)
{
  m_udf = udfread_init();
  if (!m_udf)
    return false;

  udfread_block_input* blockInput{m_blockInput.GetBlockInput(image)};
  if (!blockInput)
  {
    udfread_close(m_udf);
    m_udf = nullptr;
    return false;
  }

  if (udfread_open_input(m_udf, blockInput) < 0)
  {
    blockInput->close(blockInput);
    udfread_close(m_udf);
    m_udf = nullptr;
    return false;
  }

  return true;
}

std::shared_ptr<CUDFContext> CUDFContext::Get(const std::string& image)
{
  {
    std::unique_lock lock(g_mountLock);
    if (const auto it{g_mounts.find(image)}; it != g_mounts.end())
    {
      if (std::shared_ptr<CUDFContext> context{it->second.lock()}; context)
      {
        Keep(image, context);
        return context;
      }

      g_mounts.erase(it);
    }
  }

  // Mounting reads the volume, which over a network takes long enough to hold up the mounts of
  // other images, so it is done without the lock.
  // Cannot use make_shared as the constructor is private
  std::shared_ptr<CUDFContext> context{new CUDFContext()};
  if (!context->Mount(image))
    return nullptr;

  std::unique_lock lock(g_mountLock);

  // One mounted meanwhile is shared, and this one let go of
  if (const auto it{g_mounts.find(image)}; it != g_mounts.end())
  {
    if (std::shared_ptr<CUDFContext> mounted{it->second.lock()}; mounted)
    {
      Keep(image, mounted);
      return mounted;
    }
  }

  // One line per mount, so a run of reads that is sharing one mount is distinguishable from one
  // that is re-mounting for every file
  CLog::LogF(LOGDEBUG, "Mounted UDF volume of {}", CURL::GetRedacted(image));
  ++g_mountsMade;

  // Forget any volumes that have since been unmounted
  std::erase_if(g_mounts, [](const auto& mount) { return mount.second.expired(); });

  g_mounts[image] = context;
  Keep(image, context);

  return context;
}

size_t CUDFContext::Mounts()
{
  return g_mountsMade;
}

CUDFMount::CUDFMount(const std::string& path)
{
  if (const CURL url{path}; url.IsProtocol("udf"))
    m_context = CUDFContext::Get(url.GetHostName());
}

CUDFKeep::CUDFKeep(const std::string& path) : m_image(ImageOf(path))
{
  if (m_image.empty())
    return;

  std::unique_lock lock(g_mountLock);
  Kept& kept{g_kept[m_image]};
  ++kept.guards;
  // A volume mounted already is kept from now
  if (const auto it{g_mounts.find(m_image)}; !kept.volume && it != g_mounts.end())
    kept.volume = it->second.lock();
}

CUDFKeep::~CUDFKeep()
{
  if (m_image.empty())
    return;

  // Let go of outside the lock, as unmounting closes the image, a round trip on a network share
  std::shared_ptr<CUDFContext> volume;
  std::unique_lock lock(g_mountLock);
  if (const auto it{g_kept.find(m_image)}; it != g_kept.end() && --it->second.guards == 0)
  {
    volume = std::move(it->second.volume);
    g_kept.erase(it);
  }
  lock.unlock();
}
