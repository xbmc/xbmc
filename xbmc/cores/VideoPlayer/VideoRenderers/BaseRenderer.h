/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugInfo.h"
#include "RenderInfo.h"
#include "VideoShaders/ShaderFormats.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "utils/Geometry.h"
#include "windowing/Resolution.h"

#include <utility>
#include <vector>

#define MAX_FIELDS 3
#define NUM_BUFFERS 6

class CSetting;
struct IntegerSettingOption;

enum EFIELDSYNC
{
  FS_NONE,
  FS_TOP,
  FS_BOT
};

// Render Methods
enum RenderMethods
{
  RENDER_METHOD_AUTO     = 0,
  RENDER_METHOD_GLSL,
  RENDER_METHOD_SOFTWARE,
  RENDER_METHOD_D3D_PS,
  RENDER_METHOD_DXVA,
  RENDER_OVERLAYS        = 99   // to retain compatibility
};

struct VideoPicture;

//! The zoom, pixel ratio, vertical shift and non-linear stretch a view mode gives a picture
struct ViewModeGeometry
{
  float zoomAmount{1.0f};
  float pixelRatio{1.0f};
  float verticalShift{0.0f};
  bool nonLinearStretch{false};
};

namespace KODI::RENDERING::CAPTURE
{
struct CaptureSpec;
struct CaptureResult;
} // namespace KODI::RENDERING::CAPTURE

class CBaseRenderer
{
public:
  CBaseRenderer();
  virtual ~CBaseRenderer();

  // Player functions
  virtual bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) = 0;
  virtual bool IsConfigured() = 0;
  virtual void AddVideoPicture(const VideoPicture &picture, int index) = 0;
  virtual bool IsPictureHW(const VideoPicture& picture) { return false; }
  virtual void UnInit() = 0;
  //! Called before the renderer is deleted to be replaced by a new one for the same playback.
  virtual void PrepareForReconfigure() {}
  virtual bool Flush(bool saveBuffers) { return false; }
  virtual void SetBufferSize(int numBuffers) { }
  virtual void ReleaseBuffer(int idx) { }
  virtual bool NeedBuffer(int idx) { return false; }
  virtual bool IsGuiLayer() { return true; }
  //! True when video never reaches the framebuffer: a DRM plane, an Android
  //! SurfaceView, the Amlogic video layer. Such a renderer must produce its
  //! own capture frame; every other renderer is served by reading the framebuffer.
  virtual bool VideoBypassesFramebuffer() { return !IsGuiLayer(); }

  //! \brief Whether a part of the frame can be drawn. Without that a measured picture is never
  //! fitted to the screen. Stretch to fill still judges its limit on it.
  virtual bool CanCropSource() const { return true; }

  //! \brief Render this renderer's video frame for screencap into result.
  //! Overridden by renderers whose VideoBypassesFramebuffer() is true.
  //! Default: capture unavailable.
  virtual bool CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                                 KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return false;
  }
  //! Composite externally rendered video into a finished framebuffer capture.
  virtual bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return true;
  }
  // Render info, can be called before configure
  virtual CRenderInfo GetRenderInfo() { return CRenderInfo(); }
  virtual void Update() = 0;
  virtual void RenderUpdate(
      int index, int index2, bool clear, unsigned int flags, unsigned int alpha) = 0;
  virtual bool ConfigChanged(const VideoPicture &picture) = 0;
  /*!
   * \brief Take pictures of another size from here on, keeping all else Configure() set up.
   * The pictures the renderer holds are released.
   * \return false if the renderer has to be configured again for them
   */
  virtual bool ChangePictureSize(const VideoPicture& picture) { return false; }
  /*!
   * \brief Called when only the HDR metadata content (mastering display, MaxCLL/MaxFALL) changed
   * mid-stream
   * \return false if a required live update failed and has to be retried with the next picture,
   * true otherwise (also when no live update is needed)
   */
  virtual bool UpdateLightMetadata(const VideoPicture& picture) { return true; }
  /*! \brief True if UpdateLightMetadata() also applies changes of the mastering display metadata,
   * so that these do not require a reconfigure */
  virtual bool SupportsLiveHDRMetadata() const { return false; }

  // Feature support
  virtual bool SupportsMultiPassRendering() = 0;
  virtual bool Supports(ERENDERFEATURE feature) const { return false; }
  virtual bool Supports(ESCALINGMETHOD method) const = 0;

  virtual bool WantsDoublePass() { return false; }

  void SetFps(float fps) { m_fps = fps; }
  void SetViewMode(int viewMode);

  /*!
   * \brief The geometry a view mode gives a picture, without changing any setting
   * \param viewMode the view mode as stored
   * \param sourceFrameRatio the picture's aspect ratio
   * \param sourceHeight the picture's height, which Original shows unscaled
   * \param info the calibrated resolution the picture is shown at
   * \param settings the video settings holding the custom geometry
   * \param shapeStated whether a screen shape is stated, which shows the view modes that do not
   * survive it as Normal
   * \param stretch43 the view mode a 4:3 picture is shown in under Normal
   */
  static ViewModeGeometry ViewModeGeometryFor(int viewMode,
                                              float sourceFrameRatio,
                                              unsigned int sourceHeight,
                                              const RESOLUTION_INFO& info,
                                              const CVideoSettings& settings,
                                              bool shapeStated,
                                              int stretch43);

  //! \brief Take VideoPicture::contentRect for the frame about to be drawn. Empty leaves the
  //! stored measurement in charge.
  void SetFrameContentRect(const CRectInt& rect) { m_frameContentRect = rect; }

  /*! \brief Get video rectangle and view window
  \param source is original size of the video
  \param dest is the target rendering area honoring aspect ratio of source
  \param view is the entire target rendering area for the video (including black bars)
  */
  void GetVideoRect(CRect& source, CRect& dest, CRect& view) const;
  float GetAspectRatio() const;
  unsigned int GetOrientation() const { return m_renderOrientation; }

  static void SettingOptionsRenderMethodsFiller(const std::shared_ptr<const CSetting>& setting,
                                                std::vector<IntegerSettingOption>& list,
                                                int& current);

  void SetVideoSettings(const CVideoSettings &settings);

  // Gets debug info from render buffer
  virtual DEBUG_INFO_VIDEO GetDebugInfo(int idx) { return {}; }

protected:
  void CalcDestRect(float offsetX,
                    float offsetY,
                    float width,
                    float height,
                    float inputFrameRatio,
                    float zoomAmount,
                    float verticalShift,
                    CRect& destRect);
  void CalcNormalRenderRect(float offsetX, float offsetY, float width, float height,
                            float inputFrameRatio, float zoomAmount, float verticalShift);
  void CalculateFrameAspectRatio(unsigned int desired_width, unsigned int desired_height);
  virtual void ManageRenderArea();

  //! \brief Keep the geometry SetViewMode() computed: in the display settings, which the
  //! renderers of Kodi's playback share
  virtual void SetViewModeGeometry(const ViewModeGeometry& geometry);
  //! \brief The geometry ManageRenderArea() lays the picture out with
  virtual ViewModeGeometry GetViewModeGeometry() const;
  //! \brief The window a feature placed full screen video in, in GUI coordinates; empty where
  //! the view settings place the picture in the view window
  virtual CRect GetPlacedVideoWindow() const;

  //! \brief The content geometry's part of ManageRenderArea(): cut to the frame's own
  //! measurement, fit the mask opening, then honour a maintained ratio.
  CRect ApplyContentGeometry(float& contentRatio);
  virtual void ReorderDrawPoints();
  virtual EShaderFormat GetShaderFormat();
  void MarkDirty();
  void EnableAlwaysClip();

  //@todo drop those
  void saveRotatedCoords();//saves the current state of m_rotatedDestCoords
  void syncDestRectToRotatedPoints();//sync any changes of m_destRect to m_rotatedDestCoords
  void restoreRotatedCoords();//restore the current state of m_rotatedDestCoords from saveRotatedCoords

  unsigned int m_sourceWidth = 720;
  unsigned int m_sourceHeight = 480;
  float m_sourceFrameRatio = 1.0f;
  float m_fps = 0.0f;

  unsigned int m_renderOrientation = 0; // orientation of the video in degrees counter clockwise
  // for drawing the texture with glVertex4f (holds all 4 corner points of the destination rect
  // with correct orientation based on m_renderOrientation
  // 0 - top left, 1 - top right, 2 - bottom right, 3 - bottom left
  CPoint m_rotatedDestCoords[4];
  CPoint m_savedRotatedDestCoords[4];//saved points from saveRotatedCoords call

  CRect m_destRect;
  CRect m_sourceRect;
  CRect m_viewRect;
  CRectInt m_frameContentRect;

  // rendering flags
  unsigned m_iFlags = 0;
  AVPixelFormat m_format = AV_PIX_FMT_NONE;

  CVideoSettings m_videoSettings;

private:
  bool m_alwaysClip = false;
};
