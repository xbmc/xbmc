/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BaseRenderer.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingDefinitions.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "video/ViewModeSettings.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cstdlib> // std::abs(int) prototype
#include <optional>

CBaseRenderer::CBaseRenderer()
{
  for (int i=0; i < 4; i++)
  {
    m_rotatedDestCoords[i].x = 0;
    m_rotatedDestCoords[i].y = 0;
    m_savedRotatedDestCoords[i].x = 0;
    m_savedRotatedDestCoords[i].y = 0;
  }
}

CBaseRenderer::~CBaseRenderer() = default;

float CBaseRenderer::GetAspectRatio() const
{
  return m_sourceFrameRatio;
}

void CBaseRenderer::GetVideoRect(CRect& source, CRect& dest, CRect& view) const
{
  source = m_sourceRect;
  dest = m_destRect;
  view = m_viewRect;
}

inline void CBaseRenderer::ReorderDrawPoints()
{
  // 0 - top left, 1 - top right, 2 - bottom right, 3 - bottom left
  float origMat[4][2] = {{m_destRect.x1, m_destRect.y1},
                         {m_destRect.x2, m_destRect.y1},
                         {m_destRect.x2, m_destRect.y2},
                         {m_destRect.x1, m_destRect.y2}};

  int pointOffset = m_renderOrientation / 90;

  // if renderer doesn't support rotation
  // treat orientation as 0 degree so that
  // ffmpeg might handle it.
  if (!Supports(RENDERFEATURE_ROTATION))
  {
    pointOffset = 0;
  }

  for (int destIdx=0, srcIdx=pointOffset; destIdx < 4; destIdx++)
  {
    m_rotatedDestCoords[destIdx].x = origMat[srcIdx][0];
    m_rotatedDestCoords[destIdx].y = origMat[srcIdx][1];

    srcIdx++;
    srcIdx = srcIdx % 4;
  }
}

void CBaseRenderer::saveRotatedCoords()
{
  for (int i = 0; i < 4; i++)
    m_savedRotatedDestCoords[i] = m_rotatedDestCoords[i];
}

void CBaseRenderer::syncDestRectToRotatedPoints()
{
  m_rotatedDestCoords[0].x = m_destRect.x1;
  m_rotatedDestCoords[0].y = m_destRect.y1;
  m_rotatedDestCoords[1].x = m_destRect.x2;
  m_rotatedDestCoords[1].y = m_destRect.y1;
  m_rotatedDestCoords[2].x = m_destRect.x2;
  m_rotatedDestCoords[2].y = m_destRect.y2;
  m_rotatedDestCoords[3].x = m_destRect.x1;
  m_rotatedDestCoords[3].y = m_destRect.y2;
}

void CBaseRenderer::restoreRotatedCoords()
{
  for (int i = 0; i < 4; i++)
    m_rotatedDestCoords[i] = m_savedRotatedDestCoords[i];
}

void CBaseRenderer::CalcDestRect(float offsetX,
                                 float offsetY,
                                 float width,
                                 float height,
                                 float inputFrameRatio,
                                 float zoomAmount,
                                 float verticalShift,
                                 CRect& destRect)
{
  // if view window is empty, set empty destination
  if (height == 0 || width == 0)
  {
    destRect.SetRect(0.0f, 0.0f, 0.0f, 0.0f);
    return;
  }

  // scale up image as much as possible
  // and keep the aspect ratio (introduces with black bars)
  // calculate the correct output frame ratio (using the users pixel ratio setting
  // and the output pixel ratio setting)

  RESOLUTION_INFO adjusted;
  const float pixelRatio =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(adjusted).fPixelRatio;
  float outputFrameRatio = inputFrameRatio / pixelRatio;

  bool isRotated = false;
  if (m_renderOrientation == 90 ||
      m_renderOrientation == 270)
    isRotated = true;

  float newWidth;
  float newHeight;

  if (!isRotated)
  {
    // maximize the movie width
    newWidth = width;
    newHeight = newWidth / outputFrameRatio;
    if (newHeight > height)
    {
      newHeight = height;
      newWidth = newHeight * outputFrameRatio;
    }
  }
  else
  {
    // maximize the movie height
    newHeight = std::min(width, height);
    newWidth = newHeight / outputFrameRatio;
    if (newWidth > width)
    {
      newWidth = std::min(width, height);
      newHeight = newWidth * outputFrameRatio;
    }
  }

  // Scale the movie up by set zoom amount
  newWidth *= zoomAmount;
  newHeight *= zoomAmount;

  // if we are less than one pixel off use the complete screen instead
  if (std::abs(newWidth - width) < 1.0f)
    newWidth = width;
  if (std::abs(newHeight - height) < 1.0f)
    newHeight = height;

  // Centre the movie
  float posY = (height - newHeight) / 2;
  float posX = (width - newWidth) / 2;

  // vertical shift range -1 to 1 shifts within the top and bottom black bars
  // if there are no top and bottom black bars, this range does nothing
  float blackBarSize = std::max((height - newHeight) / 2.0f, 0.0f);
  posY += blackBarSize * std::max(std::min(verticalShift, 1.0f), -1.0f);

  // vertical shift ranges -2 to -1 and 1 to 2 will shift the image out of the screen
  // if vertical shift is -2 it will be completely shifted out the top,
  // if it's 2 it will be completely shifted out the bottom
  float shiftRange = std::min(newHeight, newHeight - (newHeight - height) / 2.0f);
  if (verticalShift > 1.0f)
    posY += shiftRange * (verticalShift - 1.0f);
  else if (verticalShift < -1.0f)
    posY += shiftRange * (verticalShift + 1.0f);

  destRect.x1 = static_cast<float>(MathUtils::round_int(static_cast<double>(posX + offsetX)));
  destRect.x2 = destRect.x1 + MathUtils::round_int(static_cast<double>(newWidth));
  destRect.y1 = static_cast<float>(MathUtils::round_int(static_cast<double>(posY + offsetY)));
  destRect.y2 = destRect.y1 + MathUtils::round_int(static_cast<double>(newHeight));
}

void CBaseRenderer::CalcNormalRenderRect(float offsetX,
                                         float offsetY,
                                         float width,
                                         float height,
                                         float inputFrameRatio,
                                         float zoomAmount,
                                         float verticalShift)
{
  CalcDestRect(offsetX, offsetY, width, height, inputFrameRatio, zoomAmount, verticalShift,
               m_destRect);

  // bail out if view window is empty
  if (height == 0 || width == 0)
    return;

  // clip as needed
  if (m_alwaysClip || !(CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() ||
                        CServiceBroker::GetWinSystem()->GetGfxContext().IsCalibrating()))
  {
    CRect original(m_destRect);
    m_destRect.Intersect(CRect(offsetX, offsetY, offsetX + width, offsetY + height));
    if (m_destRect != original)
    {
      float scaleX = m_sourceRect.Width() / original.Width();
      float scaleY = m_sourceRect.Height() / original.Height();
      m_sourceRect.x1 += (m_destRect.x1 - original.x1) * scaleX;
      m_sourceRect.y1 += (m_destRect.y1 - original.y1) * scaleY;
      m_sourceRect.x2 += (m_destRect.x2 - original.x2) * scaleX;
      m_sourceRect.y2 += (m_destRect.y2 - original.y2) * scaleY;
    }
  }

  ReorderDrawPoints();
}

//***************************************************************************************
// CalculateFrameAspectRatio()
//
// Considers the source frame size and output frame size (as suggested by mplayer)
// to determine if the pixels in the source are not square.  It calculates the aspect
// ratio of the output frame.  We consider the cases of VCD, SVCD and DVD separately,
// as these are intended to be viewed on a non-square pixel TV set, so the pixels are
// defined to be the same ratio as the intended display pixels.
// These formats are determined by frame size.
//***************************************************************************************
void CBaseRenderer::CalculateFrameAspectRatio(unsigned int desired_width, unsigned int desired_height)
{
  m_sourceFrameRatio = (float)desired_width / desired_height;

  // Check whether mplayer has decided that the size of the video file should be changed
  // This indicates either a scaling has taken place (which we didn't ask for) or it has
  // found an aspect ratio parameter from the file, and is changing the frame size based
  // on that.
  if (m_sourceWidth == desired_width && m_sourceHeight == desired_height)
    return ;

  // mplayer is scaling in one or both directions.  We must alter our Source Pixel Ratio
  float imageFrameRatio = (float)m_sourceWidth / m_sourceHeight;

  // OK, most sources will be correct now, except those that are intended
  // to be displayed on non-square pixel based output devices (ie PAL or NTSC TVs)
  // This includes VCD, SVCD, and DVD (and possibly others that we are not doing yet)
  // For this, we can base the pixel ratio on the pixel ratios of PAL and NTSC,
  // though we will need to adjust for anamorphic sources (ie those whose
  // output frame ratio is not 4:3) and for SVCDs which have 2/3rds the
  // horizontal resolution of the default NTSC or PAL frame sizes

  // The following are the defined standard ratios for PAL and NTSC pixels
  // NOTE: These aren't technically (in terms of BT601) correct - the commented values are,
  //       but it seems that many DVDs nowadays are mastered incorrectly, so two wrongs
  //       may indeed make a right.  The "wrong" values here ensure the output frame is
  //       4x3 (or 16x9)
  const float PALPixelRatio = 16.0f / 15.0f;      // 128.0f / 117.0f;
  const float NTSCPixelRatio = 8.0f / 9.0f;       // 4320.0f / 4739.0f;

  // Calculate the correction needed for anamorphic sources
  float Non4by3Correction = m_sourceFrameRatio / (4.0f / 3.0f);

  // Finally, check for a VCD, SVCD or DVD frame size as these need special aspect ratios
  if (m_sourceWidth == 352)
  { // VCD?
    if (m_sourceHeight == 240) // NTSC
      m_sourceFrameRatio = imageFrameRatio * NTSCPixelRatio;
    if (m_sourceHeight == 288) // PAL
      m_sourceFrameRatio = imageFrameRatio * PALPixelRatio;
  }
  if (m_sourceWidth == 480)
  { // SVCD?
    if (m_sourceHeight == 480) // NTSC
      m_sourceFrameRatio = imageFrameRatio * 3.0f / 2.0f * NTSCPixelRatio * Non4by3Correction;
    if (m_sourceHeight == 576) // PAL
      m_sourceFrameRatio = imageFrameRatio * 3.0f / 2.0f * PALPixelRatio * Non4by3Correction;
  }
  if (m_sourceWidth == 720)
  { // DVD?
    if (m_sourceHeight == 480) // NTSC
      m_sourceFrameRatio = imageFrameRatio * NTSCPixelRatio * Non4by3Correction;
    if (m_sourceHeight == 576) // PAL
      m_sourceFrameRatio = imageFrameRatio * PALPixelRatio * Non4by3Correction;
  }
}

void CBaseRenderer::ManageRenderArea()
{
  const CRect placed = GetPlacedVideoWindow();
  const CRect newRect =
      placed.IsEmpty() ? CServiceBroker::GetWinSystem()->GetGfxContext().GetViewWindow() : placed;
  if (newRect.Width() != m_viewRect.Width() || newRect.Height() != m_viewRect.Height())
    CLog::LogFC(LOGDEBUG, LOGVIDEO, "viewRect {:.0f}x{:.0f} -> {:.0f}x{:.0f}", m_viewRect.Width(),
                m_viewRect.Height(), newRect.Width(), newRect.Height());
  m_viewRect = newRect;

  m_sourceRect.x1 = 0.0f;
  m_sourceRect.y1 = 0.0f;
  m_sourceRect.x2 = (float)m_sourceWidth;
  m_sourceRect.y2 = (float)m_sourceHeight;

  unsigned int stereo_mode  = CONF_FLAGS_STEREO_MODE_MASK(m_iFlags);
  auto stereo_view = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView();

  if(CONF_FLAGS_STEREO_CADENCE(m_iFlags) == CONF_FLAGS_STEREO_CADANCE_RIGHT_LEFT)
  {
    if (stereo_view == RenderStereoView::LEFT)
      stereo_view = RenderStereoView::RIGHT;
    else if (stereo_view == RenderStereoView::RIGHT)
      stereo_view = RenderStereoView::LEFT;
  }

  switch(stereo_mode)
  {
    case CONF_FLAGS_STEREO_MODE_TAB:
      if (stereo_view == RenderStereoView::LEFT)
        m_sourceRect.y2 *= 0.5f;
      else if (stereo_view == RenderStereoView::RIGHT)
        m_sourceRect.y1 += m_sourceRect.y2*0.5f;
      break;

    case CONF_FLAGS_STEREO_MODE_SBS:
      if (stereo_view == RenderStereoView::LEFT)
        m_sourceRect.x2 *= 0.5f;
      else if (stereo_view == RenderStereoView::RIGHT)
        m_sourceRect.x1 += m_sourceRect.x2*0.5f;
      break;

    default:
      break;
  }

  if (!placed.IsEmpty())
  {
    m_destRect = placed;
    ReorderDrawPoints();
    return;
  }

  float contentRatio = GetAspectRatio();
  const CRect renderWindow = ApplyContentGeometry(contentRatio);
  const ViewModeGeometry geometry = GetViewModeGeometry();

  CalcNormalRenderRect(renderWindow.x1, renderWindow.y1, renderWindow.Width(),
                       renderWindow.Height(), contentRatio * geometry.pixelRatio,
                       geometry.zoomAmount, geometry.verticalShift);
}

void CBaseRenderer::SetViewModeGeometry(const ViewModeGeometry& geometry)
{
  CDisplaySettings& display = CDisplaySettings::GetInstance();
  display.SetZoomAmount(geometry.zoomAmount);
  display.SetPixelRatio(geometry.pixelRatio);
  display.SetVerticalShift(geometry.verticalShift);
  display.SetNonLinearStretched(geometry.nonLinearStretch);
}

CRect CBaseRenderer::GetPlacedVideoWindow() const
{
  return CServiceBroker::GetWinSystem()->GetGfxContext().GetPlacedVideoWindow();
}

ViewModeGeometry CBaseRenderer::GetViewModeGeometry() const
{
  const CDisplaySettings& display = CDisplaySettings::GetInstance();
  return {display.GetZoomAmount(), display.GetPixelRatio(), display.GetVerticalShift(),
          display.IsNonLinearStretched()};
}

CRect CBaseRenderer::ApplyContentGeometry(float& contentRatio)
{
  CRect renderWindow = m_viewRect;
  RESOLUTION_INFO adjusted;
  const float pixelRatio =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(adjusted).fPixelRatio;

  const CApplicationContentGeometry::RenderInputs inputs{
      CServiceBroker::GetAppComponents()
          .GetComponent<CApplicationContentGeometry>()
          ->GetRenderInputs()};

  // Normal and Custom fit the measured picture to the stated screen shape, or to the display
  // when none is stated. A stated shape collapses every other view mode to Normal.
  const bool shapeStated = CServiceBroker::GetWinSystem()->GetGfxContext().IsRasterShapeStated();
  if (shapeStated || CViewModeSettings::SurvivesStatedShape(m_videoSettings.m_ViewMode))
  {
    const KODI::VIDEO::GEOMETRY::RenderGeometry& effective = inputs.geometry;

    if (CanCropSource() && KODI::VIDEO::GEOMETRY::DescribesFrame(effective, m_sourceRect))
    {
      const KODI::VIDEO::GEOMETRY::ContentCut cut{
          KODI::VIDEO::GEOMETRY::CutToContent(effective, m_frameContentRect, m_sourceRect)};

      m_sourceRect = cut.source;
      contentRatio = cut.aspect;

      // Masks belong to a stated screen. Without one, a mixed-ratio title fills the display.
      if (shapeStated && !m_frameContentRect.IsEmpty() && inputs.maskAspect > 0.0f)
      {
        // The masks are not turned with the picture, so a turned one leaves them as stored.
        const bool turned = m_renderOrientation == 90 || m_renderOrientation == 270;
        const float shown =
            turned ? 0.0f : contentRatio * CDisplaySettings::GetInstance().GetPixelRatio();
        renderWindow =
            KODI::VIDEO::GEOMETRY::MaskOpening(inputs.maskAspect, shown, renderWindow, pixelRatio);
      }
    }
  }
  else if (m_videoSettings.m_ViewMode == ViewModeStretchToFill && renderWindow.Height() > 0.0f)
  {
    // Judged on the measured picture when there is one, so a letterboxed frame fills too.
    CRect source = m_sourceRect;
    float pictureAspect = contentRatio;
    if (KODI::VIDEO::GEOMETRY::DescribesFrame(inputs.geometry, m_sourceRect))
    {
      const KODI::VIDEO::GEOMETRY::ContentCut cut{
          KODI::VIDEO::GEOMETRY::CutToContent(inputs.geometry, m_frameContentRect, m_sourceRect)};
      if (CanCropSource())
        source = cut.source;
      pictureAspect = cut.aspect;
    }

    const float limit = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                            CSettings::SETTING_VIDEOPLAYER_STRETCHTOFILL) *
                        0.01f;
    // Judged on the window the picture is shown in, which a maintained aspect replaces below
    const CRect window =
        inputs.maintainAspect > 0.0f
            ? KODI::VIDEO::GEOMETRY::FitAspect(inputs.maintainAspect, m_viewRect, pixelRatio)
            : renderWindow;
    // CalcDestRect shows a picture turned by 90 or 270 degrees with the square of the output
    // pixel ratio over its own ratio
    const bool rotated = m_renderOrientation == 90 || m_renderOrientation == 270;
    const float turned = pixelRatio * pixelRatio;
    const auto fill = [&](float aspect)
    {
      return KODI::VIDEO::GEOMETRY::StretchToFill(
          rotated ? turned / aspect : aspect, window.Width() / window.Height() * pixelRatio, limit);
    };
    // Without a cut the whole frame is stretched, so it has to stay within the limit too.
    const std::optional<float> filled{fill(pictureAspect)};
    if (filled && (CanCropSource() || fill(contentRatio)))
    {
      m_sourceRect = source;
      contentRatio = rotated ? turned / *filled : *filled;
    }
  }

  if (inputs.maintainAspect > 0.0f)
    renderWindow = KODI::VIDEO::GEOMETRY::FitAspect(inputs.maintainAspect, m_viewRect, pixelRatio);

  return renderWindow;
}

EShaderFormat CBaseRenderer::GetShaderFormat()
{
  EShaderFormat ret = SHADER_NONE;

  // clang-format off
  if (m_format == AV_PIX_FMT_YUV420P ||
      m_format == AV_PIX_FMT_YUV422P ||
      m_format == AV_PIX_FMT_YUV444P)
    ret = SHADER_YV12;
  else if (m_format == AV_PIX_FMT_YUV420P9 ||
           m_format == AV_PIX_FMT_YUV422P9 ||
           m_format == AV_PIX_FMT_YUV444P9)
    ret = SHADER_YV12_9;
  else if (m_format == AV_PIX_FMT_YUV420P10 ||
           m_format == AV_PIX_FMT_YUV422P10 ||
           m_format == AV_PIX_FMT_YUV444P10)
    ret = SHADER_YV12_10;
  else if (m_format == AV_PIX_FMT_YUV420P12 ||
           m_format == AV_PIX_FMT_YUV422P12 ||
           m_format == AV_PIX_FMT_YUV444P12)
    ret = SHADER_YV12_12;
  else if (m_format == AV_PIX_FMT_YUV420P14 ||
           m_format == AV_PIX_FMT_YUV422P14 ||
           m_format == AV_PIX_FMT_YUV444P14)
    ret = SHADER_YV12_14;
  else if (m_format == AV_PIX_FMT_YUV420P16 ||
           m_format == AV_PIX_FMT_YUV422P16 ||
           m_format == AV_PIX_FMT_YUV444P16)
    ret = SHADER_YV12_16;
  else if (m_format == AV_PIX_FMT_NV12)
    ret = SHADER_NV12;
  else if (m_format == AV_PIX_FMT_YUYV422)
    ret = SHADER_YUY2;
  else if (m_format == AV_PIX_FMT_UYVY422)
    ret = SHADER_UYVY;
  // clang-format on
  else
    CLog::Log(LOGERROR, "CBaseRenderer::GetShaderFormat - unsupported format {}",
              m_format == AV_PIX_FMT_NONE ? "none" : av_get_pix_fmt_name(m_format));

  return ret;
}

ViewModeGeometry CBaseRenderer::ViewModeGeometryFor(int viewMode,
                                                    float sourceFrameRatio,
                                                    unsigned int sourceHeight,
                                                    const RESOLUTION_INFO& info,
                                                    const CVideoSettings& settings,
                                                    bool shapeStated,
                                                    int stretch43)
{
  viewMode = ViewModeFromStored(viewMode);

  // A stated screen shape collapses the computed view modes to Normal. The stored choice is
  // kept.
  const int mode =
      shapeStated && !CViewModeSettings::SurvivesStatedShape(viewMode) ? ViewModeNormal : viewMode;

  float screenWidth  = (float)(info.Overscan.right  - info.Overscan.left);
  float screenHeight = (float)(info.Overscan.bottom - info.Overscan.top);

  bool is43 =
      (sourceFrameRatio < 8.f / (3.f * sqrt(3.f)) && mode == ViewModeNormal && !shapeStated);

  // Splitres scaling factor
  float xscale = (float)info.iScreenWidth  / (float)info.iWidth;
  float yscale = (float)info.iScreenHeight / (float)info.iHeight;

  screenWidth   *= xscale;
  screenHeight  *= yscale;

  ViewModeGeometry geometry;

  if (mode == ViewModeStretch4x3)
  { // stretch image to 4:3 ratio
    // now we need to set the pixel ratio so that fOutputFrameRatio = 4:3.
    geometry.pixelRatio = (4.0f / 3.0f) / sourceFrameRatio;
  }
  else if (mode == ViewModeStretch16x9 || (is43 && stretch43 == ViewModeStretch16x9))
  { // stretch image to 16:9 ratio
    // stretch to the limits of the 16:9 screen.
    // incorrect behaviour, but it's what the users want, so...
    geometry.pixelRatio = (screenWidth / screenHeight) * info.fPixelRatio / sourceFrameRatio;
  }
  else if (mode == ViewModeOriginal)
  { // zoom image so that the height is the original size
    // calculate the desired output ratio
    float outputFrameRatio = sourceFrameRatio * geometry.pixelRatio / info.fPixelRatio;
    // now calculate the correct zoom amount.  First zoom to full width.
    float newHeight = screenWidth / outputFrameRatio;
    if (newHeight > screenHeight)
    { // zoom to full height
      newHeight = screenHeight;
    }
    // now work out the zoom amount so that no zoom is done
    geometry.zoomAmount = static_cast<float>(sourceHeight) / newHeight;
  }
  else if (mode == ViewModeCustom)
  {
    geometry.pixelRatio = settings.m_CustomPixelRatio;
    geometry.nonLinearStretch = settings.m_CustomNonLinStretch;
    geometry.verticalShift = settings.m_CustomVerticalShift;
  }

  return geometry;
}

void CBaseRenderer::SetViewMode(int viewMode)
{
  m_videoSettings.m_ViewMode = ViewModeFromStored(viewMode);

  // get our calibrated full screen resolution
  CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  const int stretch43 = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_STRETCH43);
  const ViewModeGeometry geometry = ViewModeGeometryFor(
      m_videoSettings.m_ViewMode, GetAspectRatio(), m_sourceHeight, context.GetResInfo(),
      m_videoSettings, context.IsRasterShapeStated(), stretch43);
  SetViewModeGeometry(geometry);

  //@TODO
  m_videoSettings.m_CustomPixelRatio = geometry.pixelRatio;
  m_videoSettings.m_CustomNonLinStretch = geometry.nonLinearStretch;
  m_videoSettings.m_CustomVerticalShift = geometry.verticalShift;
}

void CBaseRenderer::MarkDirty()
{
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty(m_destRect);
}

void CBaseRenderer::EnableAlwaysClip()
{
  m_alwaysClip = true;
}

void CBaseRenderer::SetVideoSettings(const CVideoSettings &settings)
{
  m_videoSettings = settings;
}

void CBaseRenderer::SettingOptionsRenderMethodsFiller(
    const std::shared_ptr<const CSetting>& setting,
    std::vector<IntegerSettingOption>& list,
    int& current)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13416),
                    RENDER_METHOD_AUTO);

#ifdef HAS_DX
  list.push_back(IntegerSettingOption(
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16319), RENDER_METHOD_DXVA));
  list.push_back(
      IntegerSettingOption(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13431),
                           RENDER_METHOD_D3D_PS));
  list.push_back(
      IntegerSettingOption(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13419),
                           RENDER_METHOD_SOFTWARE));
#endif
}
