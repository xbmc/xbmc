/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RPRenderManager.h"

#include "HdrOutput.h"
#include "RenderBezel.h"
#include "RenderContext.h"
#include "RenderSettings.h"
#include "RenderTranslator.h"
#include "RenderUtils.h"
#include "ServiceBroker.h"
#include "cores/RetroPlayer/buffers/BaseRenderBuffer.h"
#include "cores/RetroPlayer/buffers/IRenderBuffer.h"
#include "cores/RetroPlayer/buffers/IRenderBufferPool.h"
#include "cores/RetroPlayer/buffers/RenderBufferManager.h"
#include "cores/RetroPlayer/guibridge/GUIGameSettings.h"
#include "cores/RetroPlayer/guibridge/GUIRenderTargetFactory.h"
#include "cores/RetroPlayer/guibridge/IGUIRenderSettings.h"
#include "cores/RetroPlayer/guicontrols/GUIGameControl.h"
#include "cores/RetroPlayer/process/RPProcessInfo.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPBaseRenderer.h"
#include "cores/RetroPlayer/streams/RetroPlayerVideo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "games/GameServices.h"
#include "games/GameSettings.h"
#include "jobs/JobManager.h"
#include "pictures/Picture.h"
#include "rendering/capture/CaptureReadback.h"
#include "settings/GameSettings.h"
#include "threads/SingleLock.h"
#include "utils/ColorUtils.h"
#include "utils/ScopeGuard.h"
#include "utils/TransformMatrix.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <cstring>
#include <mutex>

extern "C"
{
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstring>

using namespace KODI;
using namespace RETRO;

namespace
{
//! A hardware frame copied into system memory, owned by whoever holds it last
class CReadbackRenderBuffer : public CBaseRenderBuffer
{
public:
  explicit CReadbackRenderBuffer(RENDERING::CAPTURE::ReadbackBuffer pixels)
    : m_pixels(std::move(pixels.pixels)),
      m_size(static_cast<size_t>(pixels.stride) * pixels.height)
  {
    // The capture has no alpha channel
    m_format = pixels.format == AV_PIX_FMT_BGRA ? AV_PIX_FMT_BGR0 : pixels.format;
    m_width = pixels.width;
    m_height = pixels.height;
  }

  bool Allocate(AVPixelFormat format, unsigned int width, unsigned int height) override
  {
    return false;
  }
  size_t GetFrameSize() const override { return m_size; }
  uint8_t* GetMemory() override { return m_pixels.get(); }
  bool UploadTexture() override { return false; }
  DataAccess GetMemoryAccess() const override { return DataAccess::READ_ONLY; }
  DataAlignment GetMemoryAlignment() const override { return DataAlignment::DATA_UNALIGNED; }
  void Release() override
  {
    if (--m_refCount <= 0)
      delete this;
  }

private:
  std::unique_ptr<uint8_t[]> m_pixels;
  size_t m_size;
};
} // namespace

CRPRenderManager::CRPRenderManager(CRPProcessInfo& processInfo)
  : m_processInfo(processInfo),
    m_renderContext(processInfo.GetRenderContext()),
    m_renderSettings(new CGUIGameSettings(processInfo)),
    m_renderControlFactory(new CGUIRenderTargetFactory(this))
{
}

void CRPRenderManager::Initialize()
{
  CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: Initializing render manager");
}

void CRPRenderManager::Deinitialize()
{
  CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: Deinitializing render manager");

  if (m_hdrOutput)
    SetHdrOutput(false);

  DestroyContext();

  for (auto& pixelScalerMap : m_scalers)
  {
    for (auto& pixelScaler : pixelScalerMap.second)
    {
      if (pixelScaler.second != nullptr)
        sws_freeContext(pixelScaler.second);
    }
  }
  m_scalers.clear();

  {
    std::unique_lock lock(m_bufferMutex);
    for (auto renderBuffer : m_renderBuffers)
      renderBuffer->Release();
    m_renderBuffers.clear();
    m_cachedFrame.clear();
    m_bHasCachedFrame = false;
    m_cachedWidth = m_cachedHeight = 0;
  }

  for (const PendingBuffer& pending : m_pendingBuffers)
  {
    if (pending.memory != nullptr)
      pending.buffer->ReleaseMemory();
    pending.buffer->Release();
  }
  m_pendingBuffers.clear();

  // Renderers may still hold GPU resources, so defer cleanup to the rendering
  // or destructor thread
  {
    std::unique_lock<std::mutex> lock{m_oldRenderersMutex};
    m_oldRenderers.merge(m_renderers);
  }

  m_state = RENDER_STATE::UNCONFIGURED;
}

bool CRPRenderManager::Configure(AVPixelFormat format,
                                 unsigned int nominalWidth,
                                 unsigned int nominalHeight,
                                 float nominalDisplayAspectRatio,
                                 unsigned int maxWidth,
                                 unsigned int maxHeight)
{
  CLog::Log(LOGINFO, "RetroPlayer[RENDER]: Configuring format {}, nominal {}x{}, max {}x{}",
            CRenderTranslator::TranslatePixelFormat(format), nominalWidth, nominalHeight, maxWidth,
            maxHeight);

  // Immutable parameters
  m_format = format;
  m_nominalWidth = nominalWidth;
  m_nominalHeight = nominalHeight;
  m_nominalDisplayAspectRatio = nominalDisplayAspectRatio;
  m_maxWidth = maxWidth;
  m_maxHeight = maxHeight;

  std::unique_lock lock(m_stateMutex);

  if (m_state != RENDER_STATE::UNCONFIGURED)
  {
    Flush();
    std::unique_lock rendererLock(m_oldRenderersMutex);
    m_oldRenderers.merge(m_renderers);
  }

  m_state = RENDER_STATE::CONFIGURING;

  return true;
}

bool CRPRenderManager::GetVideoBuffer(unsigned int width,
                                      unsigned int height,
                                      VideoStreamBuffer& buffer)
{
  // Clear any previous pending buffers. A buffer still pending here was lent
  // to the client and never handed back. If it has mapped memory, its CPU
  // access is still open.
  for (const PendingBuffer& pending : m_pendingBuffers)
  {
    if (pending.memory != nullptr)
      pending.buffer->ReleaseMemory();
    pending.buffer->Release();
  }
  m_pendingBuffers.clear();

  if (m_bFlush || m_state != RENDER_STATE::CONFIGURED)
    return false;

  // We should do our best to get a valid render buffer. If we return false,
  // the game add-on will likely allocate its own memory.
  IRenderBuffer* renderBuffer = nullptr;

  auto bufferPools = m_processInfo.GetBufferManager().GetBufferPools();

  std::sort(bufferPools.begin(), bufferPools.end(),
            [](const IRenderBufferPool* lhs, const IRenderBufferPool* rhs)
            {
              // Prefer buffer pools with a visible renderer
              if (lhs->HasVisibleRenderer() && !rhs->HasVisibleRenderer())
                return true;
              if (!lhs->HasVisibleRenderer() && rhs->HasVisibleRenderer())
                return false;

              //! @todo De-prioritize buffer pools with write-only or unaligned memory

              return false;
            });

  for (IRenderBufferPool* bufferPool : bufferPools)
  {
    renderBuffer = bufferPool->GetBuffer(width, height);
    if (renderBuffer != nullptr)
      break;
  }

  if (renderBuffer == nullptr)
    return false;

  // Starts CPU access, which lasts until the client hands the frame back
  uint8_t* const memory = renderBuffer->GetMemory();
  if (memory == nullptr)
  {
    renderBuffer->Release();
    return false;
  }

  buffer = VideoStreamBuffer{renderBuffer->GetFormat(), memory, renderBuffer->GetFrameSize(),
                             renderBuffer->GetMemoryAccess(), renderBuffer->GetMemoryAlignment()};

  m_pendingBuffers.emplace_back(PendingBuffer{renderBuffer, memory});

  return true;
}

void CRPRenderManager::AddFrame(const uint8_t* data,
                                size_t size,
                                unsigned int width,
                                unsigned int height,
                                float displayAspectRatio,
                                unsigned int orientationDegCCW)
{
  // Keep the submitted mapping alive through the last read, and close CPU access
  // before rendering or flushing can acquire the buffer.
  std::unique_lock lock(m_bufferMutex);

  if (m_bFlush || m_state != RENDER_STATE::CONFIGURED)
    return;

  // Validate parameters
  if (data == nullptr || size == 0 || width == 0 || height == 0 || displayAspectRatio < 0.0f)
    return;

  // Get render buffers to copy the frame into
  std::vector<IRenderBuffer*> renderBuffers;
  IRenderBuffer* submittedBuffer = nullptr;

  for (const PendingBuffer& pending : m_pendingBuffers)
  {
    const bool bSubmitted = (pending.memory == data);

    if (pending.memory != nullptr && !bSubmitted)
      pending.buffer->ReleaseMemory();

    if (bSubmitted)
    {
      submittedBuffer = pending.buffer;
      pending.buffer->Acquire();
      renderBuffers.emplace_back(pending.buffer);
    }

    pending.buffer->Release();
  }
  m_pendingBuffers.clear();

  // If we aren't submitting a zero-copy frame, copy into render buffer now
  if (renderBuffers.empty())
  {
    // Copy frame to buffers with visible renderers
    for (IRenderBufferPool* bufferPool : m_processInfo.GetBufferManager().GetBufferPools())
    {
      if (!bufferPool->HasVisibleRenderer())
        continue;

      IRenderBuffer* renderBuffer = bufferPool->GetBuffer(width, height);
      if (renderBuffer != nullptr)
      {
        // Keep copying locked so CheckFlush() cannot flush the pool before publication.
        // The measured CPU submission cost is modest: warm AddFrame() medians on M2 Pro
        // (-O2, packed BGR0, system memory, 1/2 pools) were ~5/11 us at 320x240,
        // ~21/41 us at 640x480, and ~149/290 us at 1920x1080.
        CopyFrame(renderBuffer, m_format, data, size, width, height);
        renderBuffers.emplace_back(renderBuffer);
      }
      else
        CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: Unable to get render buffer for frame");
    }
  }

  // Set render buffers
  for (auto renderBuffer : m_renderBuffers)
    renderBuffer->Release();
  m_renderBuffers = std::move(renderBuffers);
  ++m_framesGiven;

  // Apply video properties to render buffers
  for (auto renderBuffer : m_renderBuffers)
  {
    renderBuffer->SetDisplayAspectRatio(displayAspectRatio);
    renderBuffer->SetRotation(orientationDegCCW);
  }

  // Cache frame if it arrived after being paused
  if (m_speed == 0.0)
  {
    std::vector<uint8_t> cachedFrame = std::move(m_cachedFrame);

    if (!m_bHasCachedFrame)
    {
      // In this case, cachedFrame is definitely empty (see invariant for
      // m_bHasCachedFrame). Otherwise, cachedFrame may be empty if the frame
      // is being copied in the rendering thread. In that case, we would want
      // to leave cached frame empty to avoid caching another frame.

      cachedFrame.resize(size);
      m_bHasCachedFrame = true;
    }

    if (!cachedFrame.empty())
    {
      std::memcpy(cachedFrame.data(), data, size);
      m_cachedFrame = std::move(cachedFrame);
      m_cachedWidth = width;
      m_cachedHeight = height;
      m_cachedDisplayAspectRatio = displayAspectRatio;
      m_cachedRotationCCW = orientationDegCCW;
    }
  }

  if (submittedBuffer != nullptr)
    submittedBuffer->ReleaseMemory();
}

void CRPRenderManager::Flush()
{
  m_bFlush = true;
}

bool CRPRenderManager::BeginClientFrame()
{
  std::unique_lock lock(m_hwMutex, std::try_to_lock);
  if (!lock.owns_lock())
    return false;
  if (m_clientFrameDepth == 0 && m_hwBufferPool)
  {
    if (!m_hwBufferPool->BeginClientFrame())
      return false;
    m_hwContextBound = true;
  }
  ++m_clientFrameDepth;
  lock.release();
  return true;
}

void CRPRenderManager::EndClientFrame()
{
  if (--m_clientFrameDepth == 0)
  {
    if (m_destroyContextPending)
      DestroyContext();
    else if (m_hwContextBound)
    {
      m_hwBufferPool->EndClientFrame();
      m_hwContextBound = false;
    }
  }
  m_hwMutex.unlock();
}

bool CRPRenderManager::CreateContext(const HwContextProperties& properties)
{
  std::unique_lock lock(m_hwMutex);
  // An explicit replacement ends the closed stream's context before rebinding.
  if (m_destroyContextPending)
    DestroyContextInternal();
  if (m_hwBufferPool)
    return false;

  for (IRenderBufferPool* pool : m_processInfo.GetBufferManager().GetBufferPools())
  {
    if (!pool->SupportsHardwareRendering())
      continue;
    if (!pool->CreateContext(properties))
    {
      pool->DestroyContext();
      continue;
    }

    // Stream creation can occur inside a call that began before negotiation.
    if (m_clientFrameDepth > 0 && !pool->BeginClientFrame())
    {
      pool->DestroyContext();
      continue;
    }
    m_hwBufferPool = pool;
    m_hwContextBound = m_clientFrameDepth > 0;
    m_hasHardwareContext = true;
    return true;
  }
  return false;
}

void CRPRenderManager::DestroyContext()
{
  std::unique_lock lock(m_hwMutex);
  if (m_clientFrameDepth > 0)
  {
    // Closing a stream can reenter from UnloadGame(), which may still use GL.
    m_destroyContextPending = true;
    return;
  }
  DestroyContextInternal();
}

void CRPRenderManager::DestroyContextInternal()
{
  m_destroyContextPending = false;
  if (m_hwContextBound)
  {
    m_hwBufferPool->EndClientFrame();
    m_hwContextBound = false;
  }
  ReleaseHwRenderBuffer();
  if (m_hwBufferPool)
    m_hwBufferPool->DestroyContext();
  m_hwBufferPool = nullptr;
  m_hwContextBound = false;
  m_hasHardwareContext = false;
}

bool CRPRenderManager::Create(unsigned int width, unsigned int height)
{
  std::unique_lock lock(m_hwMutex);
  if (!m_hwBufferPool || width == 0 || height == 0 || !BeginClientFrame())
    return false;
  const UTILS::CScopeGuard<CRPRenderManager*, nullptr, void(CRPRenderManager*)> endFrame(
      [](CRPRenderManager* manager) { manager->EndClientFrame(); }, this);

  width = std::max(width, m_hwBufferWidth);
  height = std::max(height, m_hwBufferHeight);
  bool success = false;
  if (m_hwRenderBuffer)
  {
    success = (width == m_hwBufferWidth && height == m_hwBufferHeight) ||
              m_hwRenderBuffer->Allocate(AV_PIX_FMT_NONE, width, height);
  }
  else if (m_hwBufferPool->IsConfigured() || m_hwBufferPool->Configure(AV_PIX_FMT_NONE))
  {
    IRenderBuffer* buffer = m_hwBufferPool->GetBuffer(width, height);
    if (buffer && buffer->GetCurrentFramebuffer() != 0)
    {
      m_hwRenderBuffer = buffer;
      success = true;
    }
    else if (buffer)
      buffer->Release();
  }

  if (success)
  {
    m_hwBufferWidth = width;
    m_hwBufferHeight = height;
    {
      std::unique_lock framebufferLock(m_framebufferMutex);
      m_framebuffer = m_hwRenderBuffer->GetCurrentFramebuffer();
      m_framebufferWidth = width;
      m_framebufferHeight = height;
    }
    CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: Allocated a {}x{} framebuffer for the game client",
              width, height);
  }
  else
    CLog::Log(LOGERROR, "RetroPlayer[RENDER]: Failed to allocate a {}x{} framebuffer", width,
              height);
  return success;
}

void CRPRenderManager::ReleaseHwRenderBuffer()
{
  std::unique_lock hwLock(m_hwMutex);
  if (!m_hwRenderBuffer)
    return;
  {
    std::unique_lock lock(m_bufferMutex);
    std::erase_if(m_renderBuffers,
                  [this](IRenderBuffer* renderBuffer)
                  {
                    if (renderBuffer->GetPool() != m_hwBufferPool)
                      return false;
                    renderBuffer->Release();
                    return true;
                  });
  }
  {
    std::unique_lock framebufferLock(m_framebufferMutex);
    m_framebuffer = 0;
    m_framebufferWidth = m_framebufferHeight = 0;
  }
  m_hwRenderBuffer->Release();
  m_hwRenderBuffer = nullptr;
  m_hwBufferWidth = m_hwBufferHeight = 0;
  m_loggedFramebuffer = 0;
  m_loggedHardwareCapture = false;
}

uintptr_t CRPRenderManager::GetCurrentFramebuffer(unsigned int width, unsigned int height)
{
  std::unique_lock lock(m_hwMutex, std::try_to_lock);
  if (!lock.owns_lock())
  {
    // A client can ask from a thread of its own while a call into it holds the
    // lock and waits for that thread, as PPSSPP's emulation thread does.
    // Growing the framebuffer needs the context that call has current, but one
    // already large enough is answered as is.
    {
      std::unique_lock framebufferLock(m_framebufferMutex);
      if (m_framebuffer != 0 && width != 0 && height != 0 && width <= m_framebufferWidth &&
          height <= m_framebufferHeight)
        return m_framebuffer;
    }
    lock.lock();
  }
  if (!m_hwRenderBuffer || width == 0 || height == 0)
    return 0;
  if ((width > m_hwBufferWidth || height > m_hwBufferHeight) && !Create(width, height))
    return 0;
  const uintptr_t framebuffer = m_hwRenderBuffer->GetCurrentFramebuffer();
  if (framebuffer != m_loggedFramebuffer)
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: Client is rendering into framebuffer {} ({}x{})",
              framebuffer, width, height);
    m_loggedFramebuffer = framebuffer;
  }
  return framebuffer;
}

void CRPRenderManager::RenderFrame(unsigned int width,
                                   unsigned int height,
                                   float displayAspectRatio,
                                   unsigned int orientationDegCCW)
{
  std::unique_lock hwLock(m_hwMutex);
  if (m_bFlush || !m_hwContextBound || !m_hwRenderBuffer || width == 0 || height == 0 ||
      width > m_hwBufferWidth || height > m_hwBufferHeight)
    return;

  IRenderBuffer* publishBuffer =
      m_hwBufferPool->CaptureClientFrame(m_hwRenderBuffer, width, height);
  if (!publishBuffer)
    return;

  if (!m_loggedHardwareCapture)
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: First hardware frame captured on GPU ({}x{})", width,
              height);
    m_loggedHardwareCapture = true;
  }
  publishBuffer->SetSize(width, height);
  publishBuffer->SetDisplayAspectRatio(displayAspectRatio);
  publishBuffer->SetRotation(orientationDegCCW);
  publishBuffer->SetLoaded(true);

  std::unique_lock lock(m_bufferMutex);
  for (IRenderBuffer* renderBuffer : m_renderBuffers)
    renderBuffer->Release();
  m_renderBuffers = {publishBuffer};
  ++m_framesGiven;
}

void CRPRenderManager::SetSpeed(double speed)
{
  m_speed = speed;
}

void CRPRenderManager::FrameMove()
{
  FlushRendered();
  CheckFlush();

  bool bIsConfigured = false;

  {
    std::unique_lock lock(m_stateMutex);

    if (m_state == RENDER_STATE::CONFIGURING)
    {
      m_state = RENDER_STATE::CONFIGURED;

      CLog::Log(LOGINFO, "RetroPlayer[RENDER]: Renderer configured on first frame");
    }

    if (m_state == RENDER_STATE::CONFIGURED)
      bIsConfigured = true;
  }

  if (bIsConfigured)
  {
    {
      std::unique_lock<std::mutex> lock{m_oldRenderersMutex};
      for (auto& renderer : m_renderers)
        renderer->FrameMove();
    }

    UpdateHdrOutput();
  }
}

void CRPRenderManager::FlushRendered()
{
  for (IRenderBufferPool* pool : m_processInfo.GetBufferManager().GetBufferPools())
    pool->FlushRendered();
}

void CRPRenderManager::ReleaseUnusedTextures()
{
  for (const auto& renderer : m_renderers)
  {
    if (renderer->IsUnused())
      renderer->ReleaseTextures();
  }
}

void CRPRenderManager::CheckFlush()
{
  if (m_bFlush)
  {
    {
      std::unique_lock lock(m_bufferMutex);
      for (auto renderBuffer : m_renderBuffers)
        renderBuffer->Release();
      m_renderBuffers.clear();

      m_cachedFrame.clear();
      m_cachedWidth = 0;
      m_cachedHeight = 0;

      m_bHasCachedFrame = false;
    }

    {
      std::unique_lock<std::mutex> lock{m_oldRenderersMutex};
      for (const auto& renderer : m_renderers)
        renderer->Flush();
      m_oldRenderers.clear();
    }

    m_processInfo.GetBufferManager().FlushPools();

    m_bFlush = false;
  }
}

void CRPRenderManager::SetBezel(const std::string& url)
{
  if (url.empty())
    return;

  // A remote bezel can take as long as its server likes, so nothing waits for
  // the load: it keeps its own result, which is dropped if the game has gone
  auto load = std::make_shared<BezelLoad>();
  {
    std::unique_lock lock(m_bezelMutex);
    m_bezelLoad = load;
  }

  m_renderContext.JobManager().Submit(
      [load, url, textureCache = m_renderContext.TextureCache()]()
      {
        std::shared_ptr<CRenderBezel> bezel = CRenderBezel::Load(url, *textureCache);
        std::unique_lock lock(load->mutex);
        load->bezel = std::move(bezel);
        load->done = true;
      });
}

std::shared_ptr<CRenderBezel> CRPRenderManager::GetBezel()
{
  std::unique_lock lock(m_bezelMutex);

  if (m_bezelLoad)
  {
    std::unique_lock loadLock(m_bezelLoad->mutex);
    if (m_bezelLoad->done)
    {
      m_bezel = std::move(m_bezelLoad->bezel);
      m_hasBezel = static_cast<bool>(m_bezel);
      loadLock.unlock();
      m_bezelLoad.reset();
    }
  }

  return m_bezel;
}

void CRPRenderManager::RenderWindow(bool bClear, const RESOLUTION_INFO& coordsRes, bool videoLayer)
{
  // In HDR the game goes under the GUI, which Kodi composites over it. The GUI
  // pass comes first, so it takes the frame and works out where the game goes,
  // and draws the bezel, which stays in the GUI for the GUI's colour conversion.
  const bool renderGame = videoLayer == m_hdrOutput;
  if (!videoLayer)
    m_windowRendered = true;
  else if (!renderGame)
    return;

  // Clear any old renderers on the rendering thread
  {
    std::unique_lock<std::mutex> lock{m_oldRenderersMutex};
    m_oldRenderers.clear();
    ReleaseUnusedTextures();
  }

  // Get a renderer for the fullscreen window
  std::shared_ptr<CRPBaseRenderer> renderer = GetRendererForSettings(nullptr);
  if (!renderer)
    return;

  m_renderContext.SetRenderingResolution(m_renderContext.GetVideoResolution(), false);

  const std::shared_ptr<CRenderBezel> bezel = GetBezel();
  const CRect screen = m_renderContext.GetViewWindow();
  if (bezel && m_renderContext.GetGameSettings().BezelEnabled())
    renderer->SetBezelWindow(bezel->GetWindowRect(screen));

  if (!videoLayer)
  {
    const uint64_t framesGiven = m_framesGiven.load();
    m_processInfo.GetDisplayPacing().OnFrameTaken(CDisplayPacing::Clock::now(),
                                                  framesGiven != m_lastFrameTaken);
    m_lastFrameTaken = framesGiven;

    // Get a render buffer for the renderer
    IRenderBuffer* renderBuffer = GetRenderBuffer(renderer->GetBufferPool());

    if (bClear && renderBuffer == nullptr && renderGame)
      m_renderContext.Clear(m_renderContext.UseLimitedColor() ? UTILS::COLOR::LIMITED_BLACK
                                                              : UTILS::COLOR::BLACK);

    {
      CSingleExit exitLock(m_renderContext.GraphicsMutex());
      SetRendererBuffer(renderer, renderBuffer);
    }

    renderer->UpdateRenderArea();
  }

  if (renderGame)
  {
    if (m_hdrOutput)
      renderer->SetHdrLuminance(HDR_REFERENCE_WHITE, m_hdrPeak);

    RenderInternal(renderer, nullptr, bClear, 255);

    // The renderer can be shared with a control, which is drawn in the GUI
    renderer->SetHdrLuminance(0, 0);
  }

  if (!videoLayer && bezel && renderer->IsBezelShown())
    bezel->Render(screen);

  // The renderer can be shared with a control, which has no bezel
  renderer->SetBezelWindow({});

  m_renderContext.SetRenderingResolution(coordsRes, false);
}

void CRPRenderManager::UpdateHdrOutput()
{
  const bool windowRendered = m_windowRendered;
  m_windowRendered = false;

  // HDR pays off with a video filter, whose scanlines and mask cost light
  bool wanted = windowRendered &&
                CServiceBroker::GetGameServices().GameSettings().HdrWithVideoFilters() &&
                !GetEffectiveSettings(nullptr).GetShaderPreset().empty();
  if (wanted)
  {
    const std::shared_ptr<CRPBaseRenderer> renderer = GetRendererForSettings(nullptr);

    // Keep the output as it is until the filter has been tried, so one that fails to load
    // never turns HDR on, and choosing another filter doesn't leave HDR for a frame
    if (renderer && renderer->ShaderPresetPending())
      return;

    wanted = renderer && renderer->SupportsHdr() && !renderer->ShaderPresetFailed();
  }

  // A display that refused HDR is asked again once something changes
  if (!wanted)
    m_hdrRefused = false;
  else if (m_hdrRefused)
    return;

  if (wanted != m_hdrOutput)
    SetHdrOutput(wanted);
}

void CRPRenderManager::SetHdrOutput(bool hdr)
{
  CWinSystemBase* windowing = m_renderContext.Windowing();
  if (windowing == nullptr)
    return;

  if (!hdr)
  {
    windowing->SetGuiCompositing(0);
    windowing->SetHDR(nullptr);
    windowing->SetColorimetry(nullptr);
    windowing->SetVideoOutput(nullptr);
    m_hdrOutput = false;
    CLog::Log(LOGINFO, "RetroPlayer[RENDER]: Showing the game in SDR");
    return;
  }

  const unsigned int peak = GetHdrPeak(windowing->GetDisplayHDRCapabilities().GetMaxLuminance());

  VideoPicture picture;
  GetHdrOutputPicture(picture, HDR_REFERENCE_WHITE, peak);

  if (!windowing->SetVideoOutput(&picture))
  {
    CLog::Log(LOGINFO, "RetroPlayer[RENDER]: The display has no 10-bit output for HDR");
    windowing->SetVideoOutput(nullptr);
    m_hdrRefused = true;
    return;
  }

  windowing->SetColorimetry(&picture);

  if (!windowing->SetHDR(&picture) ||
      !windowing->SetGuiCompositing(static_cast<int>(picture.color_transfer)))
  {
    CLog::Log(LOGINFO, "RetroPlayer[RENDER]: The display can't show the game in HDR");
    windowing->SetGuiCompositing(0);
    windowing->SetHDR(nullptr);
    windowing->SetColorimetry(nullptr);
    windowing->SetVideoOutput(nullptr);
    m_hdrRefused = true;
    return;
  }

  m_hdrOutput = true;
  m_hdrPeak = peak;
  CLog::Log(LOGINFO, "RetroPlayer[RENDER]: Showing the game in HDR, white at {} nits, peak {} nits",
            HDR_REFERENCE_WHITE, peak);
}

bool CRPRenderManager::RenderControl(bool bClear,
                                     bool bUseAlpha,
                                     const CRect& renderRegion,
                                     const IGUIRenderSettings* renderSettings)
{
  // Clear any old renderers on the rendering thread
  {
    std::unique_lock<std::mutex> lock{m_oldRenderersMutex};
    m_oldRenderers.clear();
    ReleaseUnusedTextures();
  }

  // Get a renderer for the control
  std::shared_ptr<CRPBaseRenderer> renderer = GetRendererForSettings(renderSettings);
  if (!renderer)
    return false;

  // Get a render buffer for the renderer
  IRenderBuffer* renderBuffer = GetRenderBuffer(renderer->GetBufferPool());
  if (renderBuffer == nullptr)
    return false;

  // Calculate alpha (before SetTransform overrides the accumulated alpha)
  UTILS::COLOR::Color alpha = 255;
  if (bUseAlpha)
    alpha = m_renderContext.MergeAlpha(UTILS::COLOR::BLACK) >> 24;

  // Set fullscreen
  const bool bWasFullscreen = m_renderContext.IsFullScreenVideo();
  if (bWasFullscreen)
    m_renderContext.SetFullScreenVideo(false);

  // Set coordinates
  CRect coords = renderSettings->GetDimensions();
  m_renderContext.SetViewWindow(coords.x1, coords.y1, coords.x2, coords.y2);
  TransformMatrix mat;
  m_renderContext.SetTransform(mat, 1.0, 1.0);

  // Clear render area
  if (bClear)
  {
    CRect old = m_renderContext.GetScissors();
    CRect region = renderRegion;
    region.Intersect(old);
    m_renderContext.SetScissors(region);
    m_renderContext.Clear(m_renderContext.UseLimitedColor() ? UTILS::COLOR::LIMITED_BLACK
                                                            : UTILS::COLOR::BLACK);
    m_renderContext.SetScissors(old);
  }

  RenderInternal(renderer, renderBuffer, false, alpha);

  // Restore coordinates
  m_renderContext.RemoveTransform();

  // Restore fullscreen
  if (bWasFullscreen)
    m_renderContext.SetFullScreenVideo(true);

  return true;
}

bool CRPRenderManager::NeedsDrawing(const IGUIRenderSettings* renderSettings,
                                    RenderTargetState& state)
{
  const uint64_t frame = m_framesGiven.load();
  const CRenderVideoSettings settings = GetEffectiveSettings(renderSettings);
  const bool hdrWithVideoFilters =
      CServiceBroker::GetGameServices().GameSettings().HdrWithVideoFilters();

  const bool changed = !state.drawn || frame != state.frame || !(settings == state.settings) ||
                       hdrWithVideoFilters != state.hdrWithVideoFilters;
  state = {true, frame, settings, hdrWithVideoFilters};

  bool animated = false;
  {
    std::unique_lock<std::mutex> lock{m_oldRenderersMutex};
    for (const auto& renderer : m_renderers)
    {
      if (!renderer->IsCompatible(settings))
        continue;

      // Shown though not redrawn, so it keeps its frame and still takes the next one
      renderer->KeepAlive();
      animated = animated || renderer->IsAnimated();
    }
  }

  // Display pacing takes its timing from RenderWindow() on every refresh, the
  // HDR output (on or refused) is reconsidered when the window isn't drawn, and
  // an animated video filter keeps changing the picture while paused
  return changed || m_speed != 0.0 || m_hdrOutput || m_hdrRefused || animated;
}

void CRPRenderManager::ClearBackground()
{
  m_renderContext.Clear(0);
}

bool CRPRenderManager::SupportsRenderFeature(RENDERFEATURE feature) const
{
  //! @todo Move to ProcessInfo
  std::unique_lock<std::mutex> lock{m_oldRenderersMutex};

  for (const auto& renderer : m_renderers)
  {
    if (renderer->Supports(feature))
      return true;
  }

  return false;
}

bool CRPRenderManager::SupportsScalingMethod(SCALINGMETHOD method) const
{
  //! @todo Move to ProcessInfo
  for (IRenderBufferPool* bufferPool : m_processInfo.GetBufferManager().GetBufferPools())
  {
    CRenderVideoSettings renderSettings;
    renderSettings.SetScalingMethod(method);
    if (bufferPool->IsCompatible(renderSettings))
      return true;
  }

  return false;
}

void CRPRenderManager::RenderInternal(const std::shared_ptr<CRPBaseRenderer>& renderer,
                                      IRenderBuffer* renderBuffer,
                                      bool bClear,
                                      uint32_t alpha)
{
  CSingleExit exitLock(m_renderContext.GraphicsMutex());

  SetRendererBuffer(renderer, renderBuffer);

  renderer->SetSpeed(m_speed);
  renderer->RenderFrame(bClear, alpha);
}

void CRPRenderManager::SetRendererBuffer(const std::shared_ptr<CRPBaseRenderer>& renderer,
                                         IRenderBuffer* renderBuffer)
{
  if (renderBuffer == nullptr)
    return;

  bool bUploaded = true;

  if (!renderBuffer->IsLoaded())
  {
    bUploaded = renderBuffer->UploadTexture();
    renderBuffer->SetLoaded(true);
  }

  if (bUploaded)
    renderer->SetBuffer(renderBuffer);

  renderBuffer->Release();
}

std::shared_ptr<CRPBaseRenderer> CRPRenderManager::GetRendererForSettings(
    const IGUIRenderSettings* renderSettings)
{
  std::shared_ptr<CRPBaseRenderer> renderer;

  {
    std::unique_lock lock(m_stateMutex);
    if (m_state == RENDER_STATE::UNCONFIGURED)
      return renderer;
  }

  CRenderSettings effectiveRenderSettings;
  effectiveRenderSettings.VideoSettings() = GetEffectiveSettings(renderSettings);

  // Check renderers in order of buffer pools
  for (IRenderBufferPool* bufferPool : m_processInfo.GetBufferManager().GetBufferPools())
  {
    renderer = GetRendererForPool(bufferPool, effectiveRenderSettings);
    if (renderer)
      break;
  }

  if (renderer)
  {
    renderer->SetScalingMethod(effectiveRenderSettings.VideoSettings().GetScalingMethod());
    renderer->SetStretchMode(effectiveRenderSettings.VideoSettings().GetRenderStretchMode());
    renderer->SetRenderRotation(effectiveRenderSettings.VideoSettings().GetRenderRotation());
    renderer->SetShaderPreset(effectiveRenderSettings.VideoSettings().GetShaderPreset());
  }

  return renderer;
}

std::shared_ptr<CRPBaseRenderer> CRPRenderManager::GetRendererForPool(
    IRenderBufferPool* bufferPool, const CRenderSettings& renderSettings)
{
  std::shared_ptr<CRPBaseRenderer> renderer;

  if (!bufferPool->IsCompatible(renderSettings.VideoSettings()))
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: buffer pool is not compatible with renderer");
    return renderer;
  }

  // Don't build a renderer for a pool that cannot accept the stream's format.
  // The pool remembers the refusal, so this costs nothing after the first frame
  // and keeps the software pools quiet while a hardware stream is playing.
  if (!bufferPool->Configure(m_format))
    return renderer;

  std::unique_lock<std::mutex> lock{m_oldRenderersMutex};

  // Serialize with teardown so an old deferred flush cannot invalidate a new renderer's pool.
  if (m_bFlush)
    return renderer;

  // Get compatible renderer for this buffer pool
  for (const auto& it : m_renderers)
  {
    if (it->GetBufferPool() != bufferPool)
      continue;

    if (!it->IsCompatible(renderSettings.VideoSettings()))
      continue;

    renderer = it;
    break;
  }

  // If buffer pool has no compatible renderers, create one now
  if (!renderer)
  {
    const std::string& shaderPreset = renderSettings.VideoSettings().GetShaderPreset();

    CLog::Log(LOGDEBUG, "RetroPlayer[RENDER]: Creating renderer for {}",
              m_processInfo.GetRenderSystemName(bufferPool));

    // Try to create a renderer now, unless the shader preset has failed already
    if (shaderPreset.empty() || !m_failedShaderPresets.contains(shaderPreset))
      renderer.reset(m_processInfo.CreateRenderer(bufferPool, renderSettings));

    if (renderer && renderer->Configure(m_format))
    {
      // Ensure we have a render buffer for this renderer
      CreateRenderBuffer(renderer->GetBufferPool());

      m_renderers.insert(renderer);
    }
    else
      renderer.reset();

    // If we failed to create a renderer, blocklist the shader preset
    if (!renderer && !shaderPreset.empty())
      m_failedShaderPresets.insert(shaderPreset);
  }

  if (renderer)
    renderer->SetUsed();

  return renderer;
}

bool CRPRenderManager::HasRenderBuffer(IRenderBufferPool* bufferPool)
{
  bool bHasRenderBuffer = false;

  std::unique_lock lock(m_bufferMutex);

  auto it = std::find_if(m_renderBuffers.begin(), m_renderBuffers.end(),
                         [bufferPool](IRenderBuffer* renderBuffer)
                         { return renderBuffer->GetPool() == bufferPool; });

  if (it != m_renderBuffers.end())
    bHasRenderBuffer = true;

  return bHasRenderBuffer;
}

IRenderBuffer* CRPRenderManager::GetRenderBuffer(IRenderBufferPool* bufferPool)
{
  if (m_bFlush || m_state != RENDER_STATE::CONFIGURED)
    return nullptr;

  IRenderBuffer* renderBuffer = nullptr;

  std::unique_lock lock(m_bufferMutex);

  auto getRenderBuffer = [bufferPool](IRenderBuffer* renderBuffer)
  { return renderBuffer->GetPool() == bufferPool; };

  auto it = std::find_if(m_renderBuffers.begin(), m_renderBuffers.end(), getRenderBuffer);

  // If our renderer has no buffer, try to create one from paused frame now
  if (it == m_renderBuffers.end())
  {
    CreateRenderBuffer(bufferPool);
    it = std::find_if(m_renderBuffers.begin(), m_renderBuffers.end(), getRenderBuffer);
  }

  if (it != m_renderBuffers.end())
  {
    renderBuffer = *it;
    renderBuffer->Acquire();
  }

  return renderBuffer;
}

void CRPRenderManager::CreateRenderBuffer(IRenderBufferPool* bufferPool)
{
  if (IsHardwareRendering() || m_bFlush || m_state != RENDER_STATE::CONFIGURED)
    return;

  std::unique_lock lock(m_bufferMutex);

  if (!HasRenderBuffer(bufferPool) && m_bHasCachedFrame)
  {
    IRenderBuffer* renderBuffer =
        CreateFromCache(m_cachedFrame, m_cachedWidth, m_cachedHeight, bufferPool, m_bufferMutex);
    if (renderBuffer != nullptr)
    {
      renderBuffer->SetDisplayAspectRatio(m_cachedDisplayAspectRatio);
      renderBuffer->SetRotation(m_cachedRotationCCW);
      m_renderBuffers.emplace_back(renderBuffer);
    }
  }
}

IRenderBuffer* CRPRenderManager::CreateFromCache(std::vector<uint8_t>& cachedFrame,
                                                 unsigned int width,
                                                 unsigned int height,
                                                 IRenderBufferPool* bufferPool,
                                                 CCriticalSection& mutex)
{
  // Take ownership of cached frame
  std::vector<uint8_t> ownedFrame = std::move(cachedFrame);

  if (!ownedFrame.empty())
  {
    CLog::Log(LOGERROR, "RetroPlayer[RENDER]: Creating render buffer for renderer from cache");

    IRenderBuffer* renderBuffer = bufferPool->GetBuffer(width, height);
    if (renderBuffer != nullptr)
    {
      CSingleExit exit(mutex);
      CopyFrame(renderBuffer, m_format, ownedFrame.data(), ownedFrame.size(), width, height);
    }

    // Return ownership of cached frame
    cachedFrame = std::move(ownedFrame);

    return renderBuffer;
  }
  else
  {
    CLog::Log(LOGERROR, "RetroPlayer[RENDER]: Failed to create render buffer, no cached frame");
  }

  return nullptr;
}

void CRPRenderManager::CopyFrame(IRenderBuffer* renderBuffer,
                                 AVPixelFormat format,
                                 const uint8_t* data,
                                 size_t size,
                                 unsigned int width,
                                 unsigned int height)
{
  const uint8_t* source = data;
  uint8_t* target = renderBuffer->GetMemory();

  if (target != nullptr)
  {
    const unsigned int sourceStride = static_cast<unsigned int>(size / height);
    const unsigned int targetStride =
        static_cast<unsigned int>(renderBuffer->GetFrameSize() / renderBuffer->GetHeight());

    if (format == renderBuffer->GetFormat())
    {
      if (sourceStride == targetStride)
        std::memcpy(target, source, size);
      else
      {
        const unsigned int widthBytes = CRenderTranslator::TranslateWidthToBytes(width, format);
        if (widthBytes > 0)
        {
          for (unsigned int i = 0; i < height; i++)
            std::memcpy(target + targetStride * i, source + sourceStride * i, widthBytes);
        }
      }
    }
    else
    {
      SwsContext*& scalerContext = m_scalers[format][renderBuffer->GetFormat()];
      scalerContext = sws_getCachedContext(
          scalerContext, width, height, format, renderBuffer->GetWidth(), renderBuffer->GetHeight(),
          renderBuffer->GetFormat(), SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);

      if (scalerContext != nullptr)
      {
        uint8_t* src[] = {const_cast<uint8_t*>(source), nullptr, nullptr, nullptr};
        int srcStride[] = {static_cast<int>(sourceStride), 0, 0, 0};
        uint8_t* dst[] = {target, nullptr, nullptr, nullptr};
        int dstStride[] = {static_cast<int>(targetStride), 0, 0, 0};

        sws_scale(scalerContext, src, srcStride, 0, height, dst, dstStride);
      }
    }
  }

  renderBuffer->ReleaseMemory();
}

CRenderVideoSettings CRPRenderManager::GetEffectiveSettings(
    const IGUIRenderSettings* settings) const
{
  CRenderVideoSettings effectiveSettings = m_renderSettings->GetSettings().VideoSettings();

  if (settings != nullptr)
  {
    if (settings->HasVideoFilter())
      effectiveSettings.SetVideoFilter(settings->GetSettings().VideoSettings().GetVideoFilter());
    if (settings->HasStretchMode())
      effectiveSettings.SetRenderStretchMode(
          settings->GetSettings().VideoSettings().GetRenderStretchMode());
    if (settings->HasRotation())
      effectiveSettings.SetRenderRotation(
          settings->GetSettings().VideoSettings().GetRenderRotation());
  }

  // Sanitize settings
  if (!m_processInfo.HasScalingMethod(effectiveSettings.GetScalingMethod()))
  {
    effectiveSettings.SetScalingMethod(m_processInfo.GetDefaultScalingMethod());
  }

  return effectiveSettings;
}

void CRPRenderManager::SaveThumbnail(const std::string& thumbnailPath, const VideoFrame& frame)
{
  // The frame captured with the savestate, so that the thumbnail shows the
  // moment it was taken. A hardware-rendered game has no other frame in system
  // memory; otherwise a readable buffer on screen, or the cached frame if there
  // isn't one.
  IRenderBuffer* renderBuffer = nullptr;
  std::vector<uint8_t> cachedFrame;

  for (const auto& buffer : frame)
  {
    if (buffer->GetMemoryAccess() != DataAccess::WRITE_ONLY)
    {
      renderBuffer = buffer.get();
      renderBuffer->Acquire();
      break;
    }
  }
  if (renderBuffer == nullptr)
  {
    if (IsHardwareRendering())
      return;
    GetVideoFrame(renderBuffer, cachedFrame);
  }

  // Video frame properties
  AVPixelFormat sourceFormat = AV_PIX_FMT_NONE;
  const uint8_t* sourceData = nullptr;
  size_t sourceSize = 0;
  unsigned int width = 0;
  unsigned int height = 0;
  float displayAspectRatio = 0.0f;
  unsigned int rotationCCW = 0;

  if (renderBuffer != nullptr)
  {
    sourceFormat = renderBuffer->GetFormat();
    sourceData = renderBuffer->GetMemory();
    sourceSize = renderBuffer->GetFrameSize();
    width = renderBuffer->GetWidth();
    height = renderBuffer->GetHeight();
    displayAspectRatio = renderBuffer->GetDisplayAspectRatio();
    rotationCCW = renderBuffer->GetRotation();
  }
  else if (!cachedFrame.empty())
  {
    sourceFormat = m_format;
    sourceData = cachedFrame.data();
    sourceSize = cachedFrame.size();
    width = m_cachedWidth;
    height = m_cachedHeight;
    displayAspectRatio = m_cachedDisplayAspectRatio;
    rotationCCW = m_cachedRotationCCW;
  }

  if (sourceFormat == AV_PIX_FMT_NONE)
  {
    CLog::Log(LOGERROR, "Failed to get a video frame for savestate thumbnail");
    FreeVideoFrame(renderBuffer, std::move(cachedFrame));
    return;
  }

  std::vector<uint8_t> copiedData(sourceData, sourceData + sourceSize);

  const int stride = CRenderTranslator::TranslateWidthToBytes(width, sourceFormat);

  // Scale to the shape the frame is shown at, so non-square pixels aren't stretched
  unsigned int scaleWidth = 444;
  unsigned int scaleHeight = 250;
  CPicture::GetScale(CRenderUtils::GetDisplayWidth(width, height, displayAspectRatio), height,
                     scaleWidth, scaleHeight);

  const int bytesPerPixel = 4;
  std::vector<uint8_t> scaledImage(static_cast<size_t>(scaleWidth) * scaleHeight * bytesPerPixel);

  const AVPixelFormat outFormat = AV_PIX_FMT_BGR0;
  const int scaleStride = CRenderTranslator::TranslateWidthToBytes(scaleWidth, outFormat);

  if (CPicture::ScaleImage(copiedData.data(), width, height, stride, sourceFormat,
                           scaledImage.data(), scaleWidth, scaleHeight, scaleStride, outFormat))
  {
    //! @todo Rotate image by rotationCCW
    (void)rotationCCW;

    CPicture::CreateThumbnailFromSurface(scaledImage.data(), scaleWidth, scaleHeight, scaleStride,
                                         thumbnailPath);
  }
  else
  {
    CLog::Log(LOGERROR, "Failed to scale image from size {}x{} to size {}x{}", width, height,
              scaleWidth, scaleHeight);
  }

  FreeVideoFrame(renderBuffer, std::move(cachedFrame));
}

bool CRPRenderManager::TryCaptureVideoFrame(VideoFrame& frame)
{
  if (!frame.empty())
    return false;

  if (IsHardwareRendering())
    return ReadHardwareFrame(frame);

  std::unique_lock lock(m_bufferMutex, std::try_to_lock);
  if (!lock.owns_lock())
    return false;

  for (IRenderBuffer* buffer : m_renderBuffers)
  {
    buffer->Acquire();
    frame.emplace_back(buffer, [](IRenderBuffer* acquired) { acquired->Release(); });
  }
  return true;
}

bool CRPRenderManager::ReadHardwareFrame(VideoFrame& frame)
{
  IRenderBuffer* published = nullptr;
  {
    std::unique_lock lock(m_bufferMutex, std::try_to_lock);
    if (!lock.owns_lock() || m_renderBuffers.empty())
      return false;
    published = m_renderBuffers.front();
    published->Acquire();
  }

  RENDERING::CAPTURE::ReadbackBuffer pixels;
  bool read = false;
  if (BeginClientFrame())
  {
    if (m_hwBufferPool)
      read = m_hwBufferPool->ReadCapture(published, pixels);
    EndClientFrame();
  }
  const float displayAspectRatio = published->GetDisplayAspectRatio();
  published->Release();

  if (!read || pixels.stride <= 0)
    return false;

  auto* buffer = new CReadbackRenderBuffer(std::move(pixels));
  buffer->SetDisplayAspectRatio(displayAspectRatio);
  buffer->Acquire();
  frame.emplace_back(buffer, [](IRenderBuffer* acquired) { acquired->Release(); });
  return true;
}

void CRPRenderManager::GetVideoFrame(IRenderBuffer*& readableBuffer,
                                     std::vector<uint8_t>& cachedFrame)
{
  std::unique_lock lock(m_bufferMutex);

  // Get a readable render buffer
  auto it = std::find_if(m_renderBuffers.begin(), m_renderBuffers.end(),
                         [](const IRenderBuffer* renderBuffer)
                         { return renderBuffer->GetMemoryAccess() != DataAccess::WRITE_ONLY; });

  // Acquire buffer if one was found
  if (it != m_renderBuffers.end())
  {
    readableBuffer = *it;
    readableBuffer->Acquire();
  }
  else
  {
    // If no buffers were readable, check the cached frame
    if (m_speed == 0.0 && m_bHasCachedFrame && !m_cachedFrame.empty())
      cachedFrame = std::move(m_cachedFrame);
  }
}

void CRPRenderManager::FreeVideoFrame(IRenderBuffer* readableBuffer,
                                      std::vector<uint8_t> cachedFrame)
{
  std::unique_lock lock(m_bufferMutex);

  // Free resources
  if (readableBuffer != nullptr)
  {
    readableBuffer->ReleaseMemory();
    readableBuffer->Release();
  }
  if (!cachedFrame.empty())
  {
    m_cachedFrame = std::move(cachedFrame);
  }
}
