/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IRenderManager.h"
#include "RenderVideoSettings.h"
#include "cores/RetroPlayer/buffers/IRenderBufferPool.h"
#include "cores/RetroPlayer/guibridge/IRenderCallback.h"
#include "threads/CriticalSection.h"

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

struct SwsContext;

namespace KODI
{
namespace RETRO
{
class CGUIRenderTargetFactory;
class CRenderBezel;
class CRenderContext;
class CRenderSettings;
class CRPBaseRenderer;
class CRPProcessInfo;
class IGUIRenderSettings;
class IRenderBuffer;
class IRenderBufferPool;
struct VideoStreamBuffer;

/*!
 * \brief Renders video frames provided by the game loop
 *
 * Generally, buffer pools are registered by the windowing subsystem. A buffer
 * pool provides a software or hardware buffer to store the added frame. When
 * RenderManager is created, it instantiates all registered buffer pools.
 *
 * When a frame arrives, it is copied into a buffer from each buffer pool with
 * a visible renderer. For example, if a GLES and MMAL renderer are both
 * visible in the GUI, then the frame will be copied into two buffers.
 *
 * When it is time to render the frame, the GUI control or window calls into
 * this class through the IRenderManager interface. RenderManager selects an
 * appropriate renderer to use to render the frame. The renderer is then
 * given the buffer that came from its buffer pool.
 *
 * Special behavior is needed when the game is paused. As no new frames are
 * delivered, a newly created renderer will stay black. For this scenario,
 * when we detect a pause event, the frame is preemptively cached so that a
 * newly created renderer will have something to display.
 */
class CRPRenderManager : public IRenderManager, public IRenderCallback
{
public:
  CRPRenderManager(CRPProcessInfo& processInfo);
  ~CRPRenderManager() override = default;

  void Initialize();
  void Deinitialize();

  /*!
   * \brief Access the factory for creating GUI render targets
   */
  CGUIRenderTargetFactory* GetGUIRenderTargetFactory() { return m_renderControlFactory.get(); }

  // Stream properties, set upon configuration
  AVPixelFormat GetPixelFormat() const { return m_format; }
  unsigned int GetNominalWidth() const { return m_nominalWidth; }
  unsigned int GetNominalHeight() const { return m_nominalHeight; }
  float GetNominalDisplayAspectRatio() const { return m_nominalDisplayAspectRatio; }
  unsigned int GetMaxWidth() const { return m_maxWidth; }
  unsigned int GetMaxHeight() const { return m_maxHeight; }

  // Functions called from game loop
  bool Configure(AVPixelFormat format,
                 unsigned int nominalWidth,
                 unsigned int nominalHeight,
                 float nominalDisplayAspectRatio,
                 unsigned int maxWidth,
                 unsigned int maxHeight);
  bool GetVideoBuffer(unsigned int width, unsigned int height, VideoStreamBuffer& buffer);
  void AddFrame(const uint8_t* data,
                size_t size,
                unsigned int width,
                unsigned int height,
                float displayAspectRatio,
                unsigned int orientationDegCW);
  void Flush();
  bool CreateContext(const HwContextProperties& properties);
  bool BeginClientFrame();
  void EndClientFrame();
  void DestroyContext();
  void FlushRendered();

  // Hardware rendering functions
  bool Create(unsigned int width, unsigned int height);
  uintptr_t GetCurrentFramebuffer(unsigned int width, unsigned int height);
  void RenderFrame(unsigned int width,
                   unsigned int height,
                   float displayAspectRatio,
                   unsigned int orientationDegCCW);

  /*!
   * \brief Release the framebuffer the game client renders into
   */
  void ReleaseHwRenderBuffer();

  // Functions called from the player
  void SetSpeed(double speed);

  /*!
   * \brief Frame the game with a bezel
   *
   * The picture loads in the background. Until it has, or if it has no window
   * for the game, the game is drawn as it would be without one.
   *
   * \param url The bezel's picture
   */
  void SetBezel(const std::string& url);

  /*!
   * \brief True once a bezel has loaded that has a window for the game
   */
  bool HasBezel() const { return m_hasBezel; }

  // Functions called from render thread
  void FrameMove();

  // Implementation of IRenderManager
  void RenderWindow(bool bClear, const RESOLUTION_INFO& coordsRes, bool videoLayer) override;
  bool RenderControl(bool bClear,
                     bool bUseAlpha,
                     const CRect& renderRegion,
                     const IGUIRenderSettings* renderSettings) override;
  void ClearBackground() override;
  bool NeedsDrawing(const IGUIRenderSettings* renderSettings, RenderTargetState& state) override;

  // Implementation of IRenderCallback
  bool SupportsRenderFeature(RENDERFEATURE feature) const override;
  bool SupportsScalingMethod(SCALINGMETHOD method) const override;

  // Savestate functions
  using VideoFrame = std::vector<std::shared_ptr<IRenderBuffer>>;
  bool TryCaptureVideoFrame(VideoFrame& frame);

  /*!
   * \brief Save a thumbnail of a savestate
   *
   * \param frame The frame captured with the savestate, or empty to use the
   *        frame on screen
   */
  void SaveThumbnail(const std::string& thumbnailPath, const VideoFrame& frame = {});

private:
  /*!
   * \brief Show the game in HDR, or stop, as the settings and filter ask
   */
  void UpdateHdrOutput();

  /*!
   * \brief Put the display into HDR10 for the game, or take it out again
   */
  void SetHdrOutput(bool hdr);

  /*!
   * \brief Get or create a renderer compatible with the given render settings
   */
  std::shared_ptr<CRPBaseRenderer> GetRendererForSettings(const IGUIRenderSettings* renderSettings);

  /*!
   * \brief Get or create a renderer for the given buffer pool and render settings
   */
  std::shared_ptr<CRPBaseRenderer> GetRendererForPool(IRenderBufferPool* bufferPool,
                                                      const CRenderSettings& renderSettings);

  /*!
   * \brief Render a frame using the given renderer
   */
  void RenderInternal(const std::shared_ptr<CRPBaseRenderer>& renderer,
                      IRenderBuffer* renderBuffer,
                      bool bClear,
                      uint32_t alpha);

  /*!
   * \brief Give a renderer a new frame to draw, uploading it first if needed
   */
  void SetRendererBuffer(const std::shared_ptr<CRPBaseRenderer>& renderer,
                         IRenderBuffer* renderBuffer);

  /*!
   * \brief Return true if we have a render buffer belonging to the specified pool
   */
  bool HasRenderBuffer(IRenderBufferPool* bufferPool);

  /*!
   * \brief Get a render buffer belonging to the specified pool
   */
  IRenderBuffer* GetRenderBuffer(IRenderBufferPool* bufferPool);

  /*!
   * \brief Create a render buffer for the specified pool from a cached frame
   */
  void CreateRenderBuffer(IRenderBufferPool* bufferPool);

  /*!
   * \brief Create a render buffer and copy the cached data into it
   *
   * The cached frame is accessed by both the game and rendering threads,
   * and therefore requires synchronization.
   *
   * However, assuming the memory copy is expensive, we must avoid holding
   * the mutex during the copy.
   *
   * To allow for this, the function is permitted to invalidate its
   * cachedFrame parameter, as long as it is restored upon exit. While the
   * mutex is exited inside this function, cachedFrame is guaranteed to be
   * empty.
   *
   * \param cachedFrame The cached frame
   * \param width The width of the cached frame
   * \param height The height of the cached frame
   * \param bufferPool The buffer pool used to create the render buffer
   * \param mutex The locked mutex, to be unlocked during memory copy
   *
   * \return The render buffer if one was created from the cached frame,
   *         otherwise nullptr
   */
  IRenderBuffer* CreateFromCache(std::vector<uint8_t>& cachedFrame,
                                 unsigned int width,
                                 unsigned int height,
                                 IRenderBufferPool* bufferPool,
                                 CCriticalSection& mutex);

  /*!
   * \brief Utility function to copy a frame and rescale pixels if necessary
   */
  void CopyFrame(IRenderBuffer* renderBuffer,
                 AVPixelFormat format,
                 const uint8_t* data,
                 size_t size,
                 unsigned int width,
                 unsigned int height);

  CRenderVideoSettings GetEffectiveSettings(const IGUIRenderSettings* settings) const;

  /*!
   * \brief Get the bezel, once it has loaded
   */
  std::shared_ptr<CRenderBezel> GetBezel();

  void CheckFlush();

  /*!
   * \brief Release the textures of renderers nothing draws any more, such as
   * a filter preview that has scrolled off screen
   *
   * Called on the rendering thread with m_oldRenderersMutex held.
   */
  void ReleaseUnusedTextures();
  void DestroyContextInternal();

  /*!
   * \brief True if the game client renders its own frames on the GPU
   *
   * Hardware-rendered frames live in a GPU framebuffer and are never read back
   * to system memory, so anything that works on frame pixels has nothing to
   * work with. Asking the buffer, rather than the pixel format, keeps a
   * software stream that hasn't configured itself yet from looking like one.
   */
  bool IsHardwareRendering() const { return m_hasHardwareContext; }

  bool ReadHardwareFrame(VideoFrame& frame);
  void GetVideoFrame(IRenderBuffer*& readableBuffer, std::vector<uint8_t>& cachedFrame);
  void FreeVideoFrame(IRenderBuffer* readableBuffer, std::vector<uint8_t> cachedFrame);

  // Construction parameters
  CRPProcessInfo& m_processInfo;
  CRenderContext& m_renderContext;

  // Subsystems
  std::shared_ptr<IGUIRenderSettings> m_renderSettings;
  std::shared_ptr<CGUIRenderTargetFactory> m_renderControlFactory;

  // Stream properties
  AVPixelFormat m_format = AV_PIX_FMT_NONE;
  unsigned int m_nominalWidth{0};
  unsigned int m_nominalHeight{0};
  float m_nominalDisplayAspectRatio{0.0f}; // 0.0f means square pixels
  unsigned int m_maxWidth = 0;
  unsigned int m_maxHeight = 0;

  // Render resources
  std::set<std::shared_ptr<CRPBaseRenderer>> m_renderers;
  std::set<std::shared_ptr<CRPBaseRenderer>> m_oldRenderers;
  mutable std::mutex m_oldRenderersMutex;
  /*!
   * \brief A buffer lent to the game client to draw its next frame into
   *
   * The memory the client was given is recorded alongside the buffer, because
   * that is how the frame it hands back is recognized as the one it was lent,
   * and asking the buffer for its memory again would start another round of
   * CPU access. A null memory pointer means no CPU access was started, as with
   * a framebuffer lent by GetCurrentFramebuffer().
   */
  struct PendingBuffer
  {
    IRenderBuffer* buffer;
    uint8_t* memory;
  };
  std::vector<PendingBuffer> m_pendingBuffers; // Only access from game thread

  // The framebuffer a hardware-rendering client draws into, held for the life
  // of the stream, and the pool that owns its context.
  //
  // Exactly one, deliberately. Clients treat the framebuffer they are given as
  // theirs for the whole session and many do not clear it, drawing over what
  // the last frame left behind. Handing them alternate buffers gives each only
  // every other frame's drawing, and the frames in between show through.
  // Held across each client call, including calls made before negotiation.
  std::recursive_mutex m_hwMutex;
  unsigned int m_clientFrameDepth{0};
  bool m_hwContextBound{false};
  bool m_destroyContextPending{false};
  std::atomic<bool> m_hasHardwareContext{false};
  IRenderBuffer* m_hwRenderBuffer{nullptr};
  IRenderBufferPool* m_hwBufferPool{nullptr};

  //! \brief Size the client's framebuffer was allocated at
  //!
  //! Kept apart from the buffer's own width and height, which are set to the
  //! size of each frame the client draws so the renderer knows what part of the
  //! framebuffer to sample. Asking the buffer how large it is would then give
  //! the last frame's size, not the space available.
  unsigned int m_hwBufferWidth{0};
  unsigned int m_hwBufferHeight{0};

  //! \brief The client's framebuffer and its allocated size, for a client that
  //! asks for it from a thread of its own while one of its calls holds m_hwMutex
  std::mutex m_framebufferMutex;
  uintptr_t m_framebuffer{0};
  unsigned int m_framebufferWidth{0};
  unsigned int m_framebufferHeight{0};

  uintptr_t m_loggedFramebuffer{0};
  bool m_loggedHardwareCapture{false};
  std::vector<IRenderBuffer*> m_renderBuffers;
  std::atomic<uint64_t> m_framesGiven{0};
  uint64_t m_lastFrameTaken{0}; // Rendering thread only
  bool m_hdrOutput{false}; // Rendering thread only
  bool m_hdrRefused{false}; // Rendering thread only
  unsigned int m_hdrPeak{0}; // Rendering thread only, in nits
  bool m_windowRendered{false}; // Rendering thread only
  std::map<AVPixelFormat, std::map<AVPixelFormat, SwsContext*>> m_scalers; // From -> to -> context
  std::vector<uint8_t> m_cachedFrame;
  unsigned int m_cachedWidth = 0;
  unsigned int m_cachedHeight = 0;
  float m_cachedDisplayAspectRatio{0.0f}; // 0.0f means square pixels
  unsigned int m_cachedRotationCCW{0};
  struct BezelLoad
  {
    std::mutex mutex;
    bool done{false};
    std::shared_ptr<CRenderBezel> bezel;
  };
  std::shared_ptr<BezelLoad> m_bezelLoad;
  std::shared_ptr<CRenderBezel> m_bezel;
  std::atomic<bool> m_hasBezel{false};
  std::mutex m_bezelMutex;

  // State parameters
  enum class RENDER_STATE
  {
    UNCONFIGURED,
    CONFIGURING,
    CONFIGURED,
  };
  RENDER_STATE m_state = RENDER_STATE::UNCONFIGURED;
  bool m_bHasCachedFrame = false; // Invariant: m_cachedFrame is empty if false
  std::set<std::string> m_failedShaderPresets;
  std::atomic<bool> m_bFlush = {false};

  // Playback parameters
  std::atomic<double> m_speed = {1.0};

  // Synchronization parameters
  CCriticalSection m_stateMutex;
  CCriticalSection m_bufferMutex;
};
} // namespace RETRO
} // namespace KODI
