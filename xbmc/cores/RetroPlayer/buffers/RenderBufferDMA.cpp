/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderBufferDMA.h"

#include "ServiceBroker.h"
#include "cores/RetroPlayer/rendering/RenderTranslator.h"
#include "rendering/capture/CaptureReadback.h"
#include "utils/BufferObject.h"
#include "utils/BufferObjectFactory.h"
#if defined(HAVE_LINUX_DMA_HEAP)
#include "utils/DMAHeapBufferObject.h"
#endif
#include "utils/EGLFence.h"
#include "utils/EGLImage.h"
#include "utils/EGLUtils.h"
#if defined(HAVE_GBM) && defined(HAS_GBM_BO_MAP)
#include "utils/GBMBufferObject.h"

#include <gbm.h>
#endif
#if defined(HAVE_LINUX_MEMFD) && defined(HAVE_LINUX_UDMABUF)
#include "utils/UDMABufferObject.h"
#endif
#include "utils/log.h"
#include "windowing/WinSystem.h"
#include "windowing/linux/WinSystemEGL.h"

#include <cstring>
#include <limits>

using namespace KODI;
using namespace RETRO;

namespace
{
// From this size up, uploading a frame costs more than it is worth when a buffer
// type is available that the GPU can sample in place
constexpr unsigned int DIRECT_IMPORT_MIN_PIXELS = 1280 * 720;
constexpr EGLTimeKHR FENCE_TIMEOUT_NS = 100'000'000; // 100 ms
} // namespace

CRenderBufferDMA::CRenderBufferDMA(int fourcc)
  : m_fourcc(fourcc),
    m_bo(CBufferObject::GetBufferObject(false))
{
  auto winSystemEGL =
      dynamic_cast<KODI::WINDOWING::LINUX::CWinSystemEGL*>(CServiceBroker::GetWinSystem());

  if (winSystemEGL == nullptr)
    throw std::runtime_error("dynamic_cast failed to cast to CWinSystemEGL. This is likely due to "
                             "a build misconfiguration as DMA can only be used with EGL and "
                             "specifically platforms that implement CWinSystemEGL");

  m_egl = std::make_unique<CEGLImage>(winSystemEGL->GetEGLDisplay());

  if (CEGLUtils::HasExtension(winSystemEGL->GetEGLDisplay(), "EGL_KHR_fence_sync"))
    m_renderFence = std::make_unique<UTILS::EGL::CEGLFence>(winSystemEGL->GetEGLDisplay());

  CLog::Log(LOGDEBUG, "CRenderBufferDMA: using BufferObject type: {}", m_bo->GetName());
}

CRenderBufferDMA::~CRenderBufferDMA()
{
  if (m_renderFence)
    m_renderFence->DestroyFence();

  DeleteTexture();
}

bool CRenderBufferDMA::Allocate(AVPixelFormat format, unsigned int width, unsigned int height)
{
  // Initialize IRenderBuffer
  m_format = format;
  m_width = width;
  m_height = height;

  if (m_renderFence && RequiresCoherencyWorkaround() &&
      m_width * m_height >= DIRECT_IMPORT_MIN_PIXELS)
  {
    auto bo = CBufferObjectFactory::CreateBufferObjectByName("CGBMBufferObject");
    if (bo != nullptr && bo->CreateBufferObject(m_fourcc, m_width, m_height))
    {
      const bool imported = CreateImage(*bo);
      m_egl->DestroyImage();
      if (imported)
      {
        m_bo = std::move(bo);
        m_writeOnly = true;
        return true;
      }
    }
  }

  m_bo->CreateBufferObject(m_fourcc, m_width, m_height);

  return true;
}

DataAccess CRenderBufferDMA::GetMemoryAccess() const
{
  return m_writeOnly ? DataAccess::WRITE_ONLY : CBaseRenderBuffer::GetMemoryAccess();
}

size_t CRenderBufferDMA::GetFrameSize() const
{
  return static_cast<size_t>(m_bo->GetStride()) * m_height;
}

uint32_t CRenderBufferDMA::GetStride() const
{
  return m_bo->GetStride();
}

uint8_t* CRenderBufferDMA::GetMemory()
{
  return MapMemory(false);
}

uint8_t* CRenderBufferDMA::MapMemory(bool readOnly)
{
  std::unique_lock lock(m_memoryMutex);

  // A frame being uploaded can be read at the same time to save it, so they
  // share one mapping, and it lasts until the last of them is done
  if (m_memoryUsers == 0)
  {
    // Draws that sample the buffer in place must finish before it is written
    if (!readOnly && m_renderFence)
    {
      if (!m_renderFence->WaitFence(FENCE_TIMEOUT_NS))
        m_fenceFailed = true;
      m_renderFence->DestroyFence();

      // The GPU may still be sampling the old allocation. Give the writer a fresh one.
      if (m_fenceFailed)
      {
        auto bo = CBufferObjectFactory::CreateBufferObjectByName(m_bo->GetName());
        if (!bo || !bo->CreateBufferObject(m_fourcc, m_width, m_height) || bo->GetFd() < 0)
          return nullptr;

        m_bo = std::move(bo);
        m_fenceFailed = false;
      }
    }

    uint8_t* memory;
#if defined(HAVE_GBM) && defined(HAS_GBM_BO_MAP)
    if (auto* gbm = dynamic_cast<CGBMBufferObject*>(m_bo.get()); gbm && readOnly)
      memory = gbm->Map(GBM_BO_TRANSFER_READ);
    else
#endif
      memory = m_bo->GetMemory();
    if (memory == nullptr)
      return nullptr;

    m_bo->SyncStart();

    m_memory = memory;
  }

  ++m_memoryUsers;

  return m_memory;
}

void CRenderBufferDMA::ReleaseMemory()
{
  std::unique_lock lock(m_memoryMutex);

  if (m_memoryUsers == 0 || --m_memoryUsers > 0)
    return;

  // Close CPU access while the mapping is still there, then drop it. Ending it
  // after the unmap leaves the writes outside the bracket the GPU relies on.
  m_bo->SyncEnd();
  m_bo->ReleaseMemory();

  m_memory = nullptr;
}

bool CRenderBufferDMA::ReadFrame(RENDERING::CAPTURE::ReadbackBuffer& pixels)
{
  const size_t widthBytes = CRenderTranslator::TranslateWidthToBytes(m_width, m_format);
  if (!widthBytes || !m_height || widthBytes > std::numeric_limits<int>::max() ||
      widthBytes > std::numeric_limits<size_t>::max() / m_height)
    return false;

  auto copy = std::make_unique<uint8_t[]>(widthBytes * m_height);
  const uint8_t* source = MapMemory(true);
  if (!source)
    return false;

  const size_t stride = GetStride();
  if (stride < widthBytes || stride > std::numeric_limits<size_t>::max() / m_height)
  {
    ReleaseMemory();
    return false;
  }

  for (unsigned int row = 0; row < m_height; ++row)
    std::memcpy(copy.get() + widthBytes * row, source + stride * row, widthBytes);
  ReleaseMemory();

  pixels.pixels = std::move(copy);
  pixels.width = m_width;
  pixels.height = m_height;
  pixels.stride = static_cast<int>(widthBytes);
  pixels.format = m_format;

  return true;
}

void CRenderBufferDMA::MarkRendered()
{
  if (m_renderFence && !RequiresCoherencyWorkaround())
    m_renderPending = true;
}

void CRenderBufferDMA::FenceRendered()
{
  m_renderFence->DestroyFence();
  if (!m_renderFence->TryCreateFence())
    m_fenceFailed = true;
  m_renderPending = false;

  // The wait can come from a thread without this context, which can't flush it
  glFlush();
}

void CRenderBufferDMA::CreateTexture()
{
  glGenTextures(1, &m_textureId);

  glBindTexture(m_textureTarget, m_textureId);
  glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

  ConfigureTexture();

  glBindTexture(m_textureTarget, 0);
}

bool CRenderBufferDMA::RequiresCoherencyWorkaround() const
{
#if defined(HAVE_LINUX_DMA_HEAP)
  if (dynamic_cast<const CDMAHeapBufferObject*>(m_bo.get()) != nullptr)
    return true;
#endif
#if defined(HAVE_LINUX_MEMFD) && defined(HAVE_LINUX_UDMABUF)
  if (dynamic_cast<const CUDMABufferObject*>(m_bo.get()) != nullptr)
    return true;
#endif

  return false;
}

bool CRenderBufferDMA::UploadTexture()
{
  if (m_bo->GetFd() < 0)
    return false;

  if (!glIsTexture(m_textureId))
    CreateTexture();

  glBindTexture(m_textureTarget, m_textureId);

  // Directly sampling CPU-written DMAHeap and UDMABuf buffers has demonstrated
  // stale/torn data on tested systems, so currently upload those two backends
  // as a coherency workaround.
  if (RequiresCoherencyWorkaround())
  {
    const bool bUploaded = UploadFromMemory();

    glBindTexture(m_textureTarget, 0);

    return bUploaded;
  }

  const bool imported = CreateImage(*m_bo);
  if (imported)
    m_egl->UploadImage(m_textureTarget);

  m_egl->DestroyImage();

  glBindTexture(m_textureTarget, 0);

  return imported;
}

bool CRenderBufferDMA::CreateImage(IBufferObject& bo)
{
  uint32_t pitch = 0;
  uint32_t offset = 0;
#if defined(HAVE_GBM) && defined(HAS_GBM_BO_MAP)
  if (auto* gbm = dynamic_cast<CGBMBufferObject*>(&bo))
  {
    if (!gbm->IsSinglePlane())
      return false;
    pitch = gbm->GetExportPitch();
    offset = gbm->GetOffset();
  }
  else
#endif
    pitch = bo.GetStride();

  if (pitch < CRenderTranslator::TranslateWidthToBytes(m_width, m_format) ||
      pitch > std::numeric_limits<EGLint>::max() || offset > std::numeric_limits<EGLint>::max())
    return false;
  std::array<CEGLImage::EglPlane, CEGLImage::MAX_NUM_PLANES> planes{};
  planes[0] = {bo.GetFd(), static_cast<int>(offset), static_cast<int>(pitch), bo.GetModifier()};

  CEGLImage::EglAttrs attribs;

  attribs.width = m_width;
  attribs.height = m_height;
  attribs.format = m_fourcc;
  attribs.planes = planes;

  return m_egl->CreateImage(attribs);
}

void CRenderBufferDMA::DeleteTexture()
{
  if (glIsTexture(m_textureId))
    glDeleteTextures(1, &m_textureId);

  m_textureId = 0;
}
