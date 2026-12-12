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
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <udfread/udfread.h>

using namespace XFILE;

namespace
{
/*!
 \brief The volumes mounted, so that concurrent readers of one image share a single mount, and the
 images that a CUDFKeep keeps mounted
 */
class CUDFMounts
{
public:
  static CUDFMounts& Get()
  {
    static CUDFMounts mounts;
    return mounts;
  }

  CUDFMounts(const CUDFMounts&) = delete;
  CUDFMounts& operator=(const CUDFMounts&) = delete;

  /*!
   \brief Get the volume of an image that something holds mounted, kept if its image is guarded
   \return the volume, or nullptr if none is mounted
   */
  std::shared_ptr<CUDFContext> Find(const std::string& image)
  {
    std::unique_lock lock(m_lock);
    const auto it{m_mounts.find(image)};
    if (it == m_mounts.end())
      return nullptr;

    std::shared_ptr<CUDFContext> volume{it->second.lock()};
    if (!volume)
    {
      m_mounts.erase(it);
      return nullptr;
    }

    Keep(image, volume);
    return volume;
  }

  /*!
   \brief Add a volume just mounted, unless another was mounted meanwhile
   \return the volume to use: the one mounted meanwhile, so that it is shared and this one let go
   of, or else this one
   */
  std::shared_ptr<CUDFContext> Add(const std::string& image,
                                   const std::shared_ptr<CUDFContext>& volume)
  {
    std::unique_lock lock(m_lock);

    const auto it{m_mounts.find(image)};
    if (it != m_mounts.end())
    {
      std::shared_ptr<CUDFContext> mounted{it->second.lock()};
      if (mounted)
      {
        Keep(image, mounted);
        return mounted;
      }
    }

    // One line per mount, so a run of reads that is sharing one mount is distinguishable from one
    // that is re-mounting for every file
    CLog::LogF(LOGDEBUG, "Mounted UDF volume of {}", CURL::GetRedacted(image));
    ++m_mountsMade;

    // Forget any volumes that have since been unmounted
    std::erase_if(m_mounts, [](const auto& mount) { return mount.second.expired(); });

    m_mounts[image] = volume;
    Keep(image, volume);
    return volume;
  }

  //! Guard an image, so that its volume, mounted now or later, stays mounted until the last guard
  //! of the image goes
  void Guard(const std::string& image)
  {
    std::unique_lock lock(m_lock);
    Kept& kept{m_kept[image]};
    ++kept.guards;
    if (kept.volume)
      return;

    // A volume mounted already is kept from now
    const auto it{m_mounts.find(image)};
    if (it != m_mounts.end())
      kept.volume = it->second.lock();
  }

  //! Stop guarding an image, letting go of its volume if that was its last guard
  void Unguard(const std::string& image)
  {
    // Let go of outside the lock, as unmounting closes the image, a round trip on a network share
    std::shared_ptr<CUDFContext> volume;
    std::unique_lock lock(m_lock);
    const auto it{m_kept.find(image)};
    if (it == m_kept.end() || --it->second.guards > 0)
      return;

    volume = std::move(it->second.volume);
    m_kept.erase(it);
  }

  //! Volumes mounted so far
  size_t Mounts() const { return m_mountsMade; }

private:
  CUDFMounts() = default;

  //! An image that some CUDFKeep guards: how many, and its volume once something has mounted it
  struct Kept
  {
    size_t guards{0};
    std::shared_ptr<CUDFContext> volume;
  };

  //! Keep a volume mounted if its image is guarded. m_lock must be held.
  void Keep(const std::string& image, const std::shared_ptr<CUDFContext>& volume)
  {
    const auto it{m_kept.find(image)};
    if (it != m_kept.end() && !it->second.volume)
      it->second.volume = volume;
  }

  CCriticalSection m_lock;

  //! Volumes currently mounted, by image
  std::map<std::string, std::weak_ptr<CUDFContext>, std::less<>> m_mounts;

  //! The images guarded by a CUDFKeep, by path
  std::map<std::string, Kept, std::less<>> m_kept;

  std::atomic<size_t> m_mountsMade{0};
};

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
  CUDFMounts& mounts{CUDFMounts::Get()};
  std::shared_ptr<CUDFContext> mounted{mounts.Find(image)};
  if (mounted)
    return mounted;

  // Mounting reads the volume, which over a network takes long enough to hold up the mounts of
  // other images, so it is done without the lock.
  // Cannot use make_shared as the constructor is private
  std::shared_ptr<CUDFContext> context{new CUDFContext()};
  if (!context->Mount(image))
    return nullptr;

  return mounts.Add(image, context);
}

size_t CUDFContext::Mounts()
{
  return CUDFMounts::Get().Mounts();
}

CUDFMount::CUDFMount(const std::string& path)
{
  if (const CURL url{path}; url.IsProtocol("udf"))
    m_context = CUDFContext::Get(url.GetHostName());
}

CUDFKeep::CUDFKeep(const std::string& path) : m_image(ImageOf(path))
{
  if (!m_image.empty())
    CUDFMounts::Get().Guard(m_image);
}

CUDFKeep::~CUDFKeep()
{
  Release();
}

CUDFKeep::CUDFKeep(CUDFKeep&& other) noexcept : m_image(std::exchange(other.m_image, {}))
{
}

CUDFKeep& CUDFKeep::operator=(CUDFKeep&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_image = std::exchange(other.m_image, {});
  }
  return *this;
}

void CUDFKeep::Release()
{
  if (m_image.empty())
    return;

  CUDFMounts::Get().Unguard(m_image);
  m_image.clear();
}
