/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/RetroPlayer/buffers/BaseRenderBuffer.h"

#include <atomic>
#include <memory>
#include <mutex>

#include "system_gl.h"

class CEGLImage;
class IBufferObject;

namespace KODI
{
namespace UTILS::EGL
{
class CEGLFence;
}

namespace RETRO
{
/**
 * @brief Common DMA-buffer allocation, CPU access and EGL import behavior.
 *
 * API-specific subclasses provide the upload fallback used for backends that
 * currently require the coherency workaround.
 *
 */
class CRenderBufferDMA : public CBaseRenderBuffer
{
public:
  explicit CRenderBufferDMA(int fourcc);
  ~CRenderBufferDMA() override;

  // Implementation of IRenderBuffer via CBaseRenderBuffer
  bool Allocate(AVPixelFormat format, unsigned int width, unsigned int height) override;
  DataAccess GetMemoryAccess() const override;
  size_t GetFrameSize() const override;
  uint8_t* GetMemory() override;
  void ReleaseMemory() override;
  bool ReadFrame(RENDERING::CAPTURE::ReadbackBuffer& pixels) override;
  bool UploadTexture() override;

  GLuint TextureID() const { return m_textureId; }

  /*!
   * \brief Called after drawing from the texture, which the GPU may be
   * sampling in place
   */
  void MarkRendered();

  /*!
   * \brief True if the buffer was drawn in place since its last fence
   */
  bool IsRenderPending() const { return m_renderPending; }

  /*!
   * \brief Fence the draws so far, so the next write to the buffer waits for them
   *
   * Must be called on the rendering thread.
   */
  void FenceRendered();

protected:
  virtual bool UploadFromMemory() = 0;
  virtual void ConfigureTexture() = 0;

  uint32_t GetStride() const;

  // Construction parameters
  const int m_fourcc = 0;

  const GLenum m_textureTarget = GL_TEXTURE_2D;
  GLuint m_textureId = 0;

private:
  uint8_t* MapMemory(bool readOnly);
  void CreateTexture();
  void DeleteTexture();
  bool CreateImage(IBufferObject& bo);
  bool RequiresCoherencyWorkaround() const;

  std::unique_ptr<CEGLImage> m_egl;
  std::unique_ptr<IBufferObject> m_bo;
  bool m_writeOnly{false}; //!< A GBM buffer, mapped for writing only
  std::unique_ptr<UTILS::EGL::CEGLFence> m_renderFence;
  std::atomic<bool> m_renderPending{false};
  bool m_fenceFailed{false};

  // CPU access to the buffer
  std::mutex m_memoryMutex;
  unsigned int m_memoryUsers{0};
  uint8_t* m_memory{nullptr};
};
} // namespace RETRO
} // namespace KODI
