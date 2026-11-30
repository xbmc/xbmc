/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/GameSettings.h"
#include "cores/RetroPlayer/rendering/RenderSettings.h"
#include "cores/RetroPlayer/rendering/RenderUtils.h"
#include "utils/Geometry.h"

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <memory>
#include <stdint.h>

namespace KODI
{
namespace SHADER
{
class IShaderPreset;
}

namespace RETRO
{
class CRenderContext;
class IRenderBuffer;
class IRenderBufferPool;

class CRPBaseRenderer
{
public:
  CRPBaseRenderer(const CRenderSettings& renderSettings,
                  CRenderContext& context,
                  std::shared_ptr<IRenderBufferPool> bufferPool);
  virtual ~CRPBaseRenderer();

  /*!
   * \brief Get the buffer pool used by this renderer
   */
  IRenderBufferPool* GetBufferPool() { return m_bufferPool.get(); }

  // Player functions
  bool Configure(AVPixelFormat format);
  void FrameMove();
  void SetBuffer(IRenderBuffer* buffer);
  void SetSpeed(double speed);
  void RenderFrame(bool clear, uint8_t alpha);

  // Feature support
  virtual bool Supports(RENDERFEATURE feature) const = 0;
  bool IsCompatible(const CRenderVideoSettings& settings) const;
  virtual SCALINGMETHOD GetDefaultScalingMethod() const = 0;

  // Public renderer interface
  virtual void Flush();

  // Get render settings
  const CRenderSettings& GetRenderSettings() const { return m_renderSettings; }

  // Set render settings
  void SetScalingMethod(SCALINGMETHOD method);
  void SetStretchMode(STRETCHMODE stretchMode);
  void SetRenderRotation(unsigned int rotationDegCCW);
  void SetShaderPreset(const std::string& presetPath, unsigned int revision = 0);
  void SetShaderParameters(const SHADER::ShaderParameterMap& parameters);

  /*!
   * \brief True if the renderer loaded its shader preset at another revision
   */
  bool IsOutdated(unsigned int revision) const;

  /*!
   * \brief True if the renderer can draw frames for an HDR10 output
   */
  virtual bool SupportsHdr() const { return false; }

  /*!
   * \brief Whether the shader preset is still to be tried
   */
  bool ShaderPresetPending() const
  {
    return m_bShadersNeedUpdate && !m_renderSettings.VideoSettings().GetShaderPreset().empty();
  }

  /*!
   * \brief Whether the shader preset was tried and couldn't be used, leaving the
   * plain picture
   */
  bool ShaderPresetFailed() const
  {
    return !m_bShadersNeedUpdate && !m_bUseShaderPreset &&
           !m_renderSettings.VideoSettings().GetShaderPreset().empty();
  }

  /*!
   * \brief Draw for an HDR10 output, at the given luminance in nits
   *
   * \param paperWhite, peak The luminance of ordinary colours and of the
   *        brightest light, or 0 to draw for SDR
   */
  void SetHdrLuminance(unsigned int paperWhite, unsigned int peak)
  {
    m_hdrPaperWhite = paperWhite;
    m_hdrPeak = peak;
  }

  /*!
   * \brief Draw the game inside a bezel's window, where the bezel frames it well
   *
   * \param window The window on screen, or an empty rectangle for no bezel
   */
  void SetBezelWindow(const CRect& window) { m_bezelWindow = window; }

  /*!
   * \brief Work out where the current frame goes without drawing it
   */
  void UpdateRenderArea();

  /*!
   * \brief True if the current frame goes inside the bezel's window
   */
  bool IsBezelShown() const { return m_bezelShown; }

  // Rendering properties
  bool IsVisible() const;
  IRenderBuffer* GetRenderBuffer() const;

  /*!
   * \brief Record that the renderer was asked for in the current frame
   */
  void SetUsed();

  /*!
   * \brief Check if the renderer wasn't asked for in the last frame, so its
   * textures can be released
   */
  bool IsUnused() const;

  /*!
   * \brief Release the frame and textures of a renderer that isn't being drawn,
   * keeping its compiled shaders for when it's drawn again
   */
  void ReleaseTextures();

protected:
  // Protected renderer interface
  virtual bool ConfigureInternal() { return true; }
  virtual void RenderInternal(uint8_t alpha) = 0;
  virtual void FlushInternal() {}

  // Construction parameters
  CRenderContext& m_context;
  std::shared_ptr<IRenderBufferPool> m_bufferPool;

  // Stream properties
  bool m_bConfigured = false;
  AVPixelFormat m_format = AV_PIX_FMT_NONE;

  // Rendering properties
  CRenderSettings m_renderSettings;
  IRenderBuffer* m_renderBuffer = nullptr;

  // Geometry properties
  CRect m_sourceRect;
  float m_fullDestWidth{0.0f};
  float m_fullDestHeight{0.0f};
  float m_lastTargetWidth{0.0f};
  float m_lastTargetHeight{0.0f};
  ViewportCoordinates m_rotatedDestCoords{};
  unsigned int m_hdrPaperWhite{0};
  unsigned int m_hdrPeak{0}; // 0 for SDR
  CRect m_bezelWindow;
  bool m_bezelShown{false};

  // Video shaders
  void UpdateShaders();
  std::unique_ptr<SHADER::IShaderPreset> m_shaderPreset;

  bool m_bShadersNeedUpdate = true;
  bool m_bShaderParametersNeedUpdate = false;
  bool m_bUseShaderPreset = false;

private:
  /*!
   * \brief Calculate driven dimensions
   */
  virtual void ManageRenderArea(const IRenderBuffer& renderBuffer);

  void MarkDirty();

  /*!
   * \brief Performs whatever necessary before rendering the frame
   */
  void PreRender(bool clear);

  /*!
   * \brief Performs whatever necessary after a frame has been rendered
   */
  void PostRender();

  // Utility functions
  void GetScreenDimensions(float& screenWidth, float& screenHeight, float& screenPixelRatio);

  uint64_t m_renderFrameCount = 0;
  uint64_t m_lastRender = 0;
  uint64_t m_lastUse = 0;
  bool m_texturesReleased = false;
};
} // namespace RETRO
} // namespace KODI
