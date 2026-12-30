/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Map.h"

#include <optional>
#include <string>
#include <string_view>

#include <fmt/format.h>

// VideoSettings.h: interface for the CVideoSettings class.
//
//////////////////////////////////////////////////////////////////////

enum EINTERLACEMETHOD
{
  VS_INTERLACEMETHOD_NONE=0,
  VS_INTERLACEMETHOD_AUTO=1,
  VS_INTERLACEMETHOD_RENDER_BLEND=2,
  VS_INTERLACEMETHOD_RENDER_WEAVE=4,
  VS_INTERLACEMETHOD_RENDER_BOB=6,
  VS_INTERLACEMETHOD_DEINTERLACE=7,
  VS_INTERLACEMETHOD_VDPAU_BOB=8,
  VS_INTERLACEMETHOD_VDPAU_INVERSE_TELECINE=11,
  VS_INTERLACEMETHOD_VDPAU_TEMPORAL=12,
  VS_INTERLACEMETHOD_VDPAU_TEMPORAL_HALF=13,
  VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL=14,
  VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL_HALF=15,
  VS_INTERLACEMETHOD_DEINTERLACE_HALF=16,
  VS_INTERLACEMETHOD_VAAPI_BOB = 22,
  VS_INTERLACEMETHOD_VAAPI_MADI = 23,
  VS_INTERLACEMETHOD_VAAPI_MACI = 24,
  VS_INTERLACEMETHOD_DXVA_AUTO = 32,
  VS_INTERLACEMETHOD_MAX // do not use and keep as last enum value.
};

template<>
struct fmt::formatter<EINTERLACEMETHOD> : fmt::formatter<std::string_view>
{
  template<typename FormatContext>
  constexpr auto format(const EINTERLACEMETHOD& interlaceMethod, FormatContext& ctx)
  {
    const auto it = interlaceMethodMap.find(interlaceMethod);
    if (it == interlaceMethodMap.cend())
      throw std::range_error("no interlace method string found");

    return fmt::formatter<string_view>::format(it->second, ctx);
  }

  static constexpr std::string_view ToString(EINTERLACEMETHOD m) noexcept
  {
    const auto it = interlaceMethodMap.find(m);
    return it != interlaceMethodMap.cend() ? it->second : "unknown";
  }

private:
  static constexpr auto interlaceMethodMap = make_map<EINTERLACEMETHOD, std::string_view>({
      {VS_INTERLACEMETHOD_NONE, "none"},
      {VS_INTERLACEMETHOD_AUTO, "auto"},
      {VS_INTERLACEMETHOD_RENDER_BLEND, "render blend"},
      {VS_INTERLACEMETHOD_RENDER_WEAVE, "render weave"},
      {VS_INTERLACEMETHOD_RENDER_BOB, "render bob"},
      {VS_INTERLACEMETHOD_DEINTERLACE, "deinterlace"},
      {VS_INTERLACEMETHOD_VDPAU_BOB, "vdpau bob"},
      {VS_INTERLACEMETHOD_VDPAU_INVERSE_TELECINE, "vdpau inverse telecine"},
      {VS_INTERLACEMETHOD_VDPAU_TEMPORAL, "vdpau temporal"},
      {VS_INTERLACEMETHOD_VDPAU_TEMPORAL_HALF, "vdpau temporal half"},
      {VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL, "vdpau temporal spatial"},
      {VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL_HALF, "vdpau temporal spatial half"},
      {VS_INTERLACEMETHOD_DEINTERLACE_HALF, "deinterlace half"},
      {VS_INTERLACEMETHOD_VAAPI_BOB, "vaapi bob"},
      {VS_INTERLACEMETHOD_VAAPI_MADI, "vaapi madi"},
      {VS_INTERLACEMETHOD_VAAPI_MACI, "vaapi maci"},
      {VS_INTERLACEMETHOD_DXVA_AUTO, "dxva auto"},
  });
};

enum ESCALINGMETHOD
{
  VS_SCALINGMETHOD_NEAREST=0,
  VS_SCALINGMETHOD_LINEAR,
  VS_SCALINGMETHOD_CUBIC_B_SPLINE,
  VS_SCALINGMETHOD_CUBIC_MITCHELL,
  VS_SCALINGMETHOD_CUBIC_CATMULL,
  VS_SCALINGMETHOD_CUBIC_0_075,
  VS_SCALINGMETHOD_CUBIC_0_1,
  VS_SCALINGMETHOD_LANCZOS2,
  VS_SCALINGMETHOD_LANCZOS3_FAST,
  VS_SCALINGMETHOD_LANCZOS3,
  VS_SCALINGMETHOD_SINC8,
  VS_SCALINGMETHOD_BICUBIC_SOFTWARE,
  VS_SCALINGMETHOD_LANCZOS_SOFTWARE,
  VS_SCALINGMETHOD_SINC_SOFTWARE,
  VS_SCALINGMETHOD_VDPAU_HARDWARE,
  VS_SCALINGMETHOD_DXVA_HARDWARE,
  VS_SCALINGMETHOD_AUTO,
  VS_SCALINGMETHOD_SPLINE36_FAST,
  VS_SCALINGMETHOD_SPLINE36,
  VS_SCALINGMETHOD_MAX // do not use and keep as last enum value.
};

template<>
struct fmt::formatter<ESCALINGMETHOD> : fmt::formatter<std::string_view>
{
public:
  template<typename FormatContext>
  constexpr auto format(const ESCALINGMETHOD& scalingMethod, FormatContext& ctx)
  {
    const auto it = scalingMethodMap.find(scalingMethod);
    if (it == scalingMethodMap.cend())
      throw std::range_error("no scaling method string found");

    return fmt::formatter<string_view>::format(it->second, ctx);
  }

  static constexpr std::string_view ToString(ESCALINGMETHOD m) noexcept
  {
    const auto it = scalingMethodMap.find(m);
    return it != scalingMethodMap.cend() ? it->second : "unknown";
  }

private:
  static constexpr auto scalingMethodMap = make_map<ESCALINGMETHOD, std::string_view>({
      {VS_SCALINGMETHOD_NEAREST, "nearest neighbour"},
      {VS_SCALINGMETHOD_LINEAR, "linear"},
      {VS_SCALINGMETHOD_CUBIC_B_SPLINE, "cubic b spline"},
      {VS_SCALINGMETHOD_CUBIC_MITCHELL, "cubic mitchell"},
      {VS_SCALINGMETHOD_CUBIC_CATMULL, "cubic catmull"},
      {VS_SCALINGMETHOD_CUBIC_0_075, "cubic 0/075"},
      {VS_SCALINGMETHOD_CUBIC_0_1, "cubic 0/1"},
      {VS_SCALINGMETHOD_LANCZOS2, "lanczos2"},
      {VS_SCALINGMETHOD_LANCZOS3_FAST, "lanczos3 fast"},
      {VS_SCALINGMETHOD_LANCZOS3, "lanczos3"},
      {VS_SCALINGMETHOD_SINC8, "sinc8"},
      {VS_SCALINGMETHOD_BICUBIC_SOFTWARE, "bicubic software"},
      {VS_SCALINGMETHOD_LANCZOS_SOFTWARE, "lanczos software"},
      {VS_SCALINGMETHOD_SINC_SOFTWARE, "sinc software"},
      {VS_SCALINGMETHOD_VDPAU_HARDWARE, "vdpau"},
      {VS_SCALINGMETHOD_DXVA_HARDWARE, "dxva"},
      {VS_SCALINGMETHOD_AUTO, "auto"},
      {VS_SCALINGMETHOD_SPLINE36_FAST, "spline36 fast"},
      {VS_SCALINGMETHOD_SPLINE36, "spline36"},
  });

  static_assert(VS_SCALINGMETHOD_MAX == scalingMethodMap.size(),
                "scalingMethodMap doesn't match the size of ESCALINGMETHOD, did you forget to "
                "add/remove a mapping?");
};

enum ETONEMAPMETHOD
{
  VS_TONEMAPMETHOD_OFF = 0,
  VS_TONEMAPMETHOD_REINHARD = 1,
  VS_TONEMAPMETHOD_ACES = 2,
  VS_TONEMAPMETHOD_HABLE = 3,
  VS_TONEMAPMETHOD_MAX
};

template<>
struct fmt::formatter<ETONEMAPMETHOD> : fmt::formatter<std::string_view>
{
public:
  template<typename FormatContext>
  constexpr auto format(const ETONEMAPMETHOD& tonemapMethod, FormatContext& ctx)
  {
    const auto it = tonemapMethodMap.find(tonemapMethod);
    if (it == tonemapMethodMap.cend())
      throw std::range_error("no tonemap method string found");

    return fmt::formatter<string_view>::format(it->second, ctx);
  }

  static constexpr std::string_view ToString(ETONEMAPMETHOD m) noexcept
  {
    const auto it = tonemapMethodMap.find(m);
    return it != tonemapMethodMap.cend() ? it->second : "unknown";
  }

private:
  static constexpr auto tonemapMethodMap = make_map<ETONEMAPMETHOD, std::string_view>({
      {VS_TONEMAPMETHOD_OFF, "off"},
      {VS_TONEMAPMETHOD_REINHARD, "reinhard"},
      {VS_TONEMAPMETHOD_ACES, "aces"},
      {VS_TONEMAPMETHOD_HABLE, "hable"},
  });

  static_assert(VS_TONEMAPMETHOD_MAX == tonemapMethodMap.size(),
                "tonemapMethodMap doesn't match the size of ETONEMAPMETHOD, did you forget to "
                "add/remove a mapping?");
};

// The values are stored per file and in settings; the missing ones belong to removed modes.
enum ViewMode
{
  ViewModeNormal = 0,
  ViewModeStretch4x3 = 2,
  ViewModeStretch16x9 = 4,
  ViewModeOriginal = 5,
  ViewModeCustom = 6,
  ViewModeStretchToFill = 10
};

//! The view mode a stored value names, or Normal for one no mode has.
constexpr int ViewModeFromStored(int value)
{
  switch (value)
  {
    case ViewModeStretch4x3:
    case ViewModeStretch16x9:
    case ViewModeOriginal:
    case ViewModeCustom:
    case ViewModeStretchToFill:
      return value;
    default:
      return ViewModeNormal;
  }
}

class CVideoSettings
{
public:
  CVideoSettings();
  ~CVideoSettings() = default;

  bool operator!=(const CVideoSettings &right) const;

  EINTERLACEMETHOD m_InterlaceMethod;
  ESCALINGMETHOD m_ScalingMethod;
  int m_ViewMode; // current view mode
  float m_CustomZoomAmount; // custom setting zoom amount
  float m_CustomPixelRatio; // custom setting pixel ratio
  float m_CustomVerticalShift; // custom setting vertical shift
  bool  m_CustomNonLinStretch;
  int m_AudioStream;
  float m_VolumeAmplification;
  int m_SubtitleStream;
  float m_SubtitleDelay;
  int m_subtitleVerticalPosition{0};
  bool m_subtitleVerticalPositionSave{false};
  bool m_SubtitleOn;
  float m_Brightness;
  float m_Contrast;
  float m_Hue;
  float m_Saturation;
  float m_Gamma;
  float m_NoiseReduction;
  bool m_PostProcess;
  float m_Sharpness;
  float m_AudioDelay;
  int m_ResumeTime;
  int m_StereoMode;
  bool m_StereoInvert;
  int m_VideoStream;
  ETONEMAPMETHOD m_ToneMapMethod;
  float m_ToneMapParam;
  int m_Orientation;
  int m_CenterMixLevel; // relative to metadata or default

  //! \brief Display aspect ratio the viewer declared for this file, 0 for none. Overrides
  //! anything measured, with no plausibility check.
  float m_declaredAspect{0.0f};

  //! \brief When m_declaredAspect was set. Empty when there is no declaration.
  std::string m_declaredOn;

  //! \brief What detection reported at the moment of declaring, or 0 if it had no answer.
  float m_detectedWhenDeclared{0.0f};

  //! \brief Declare \p ratio as what the content is, stamping the two members above.
  void DeclareAspect(float ratio, float detectedNow);

  //! \brief Withdraw the declaration and the provenance that travelled with it.
  void ClearDeclaredAspect();

  std::optional<bool>
      m_isDefaultVideoSettings; //!< true: default video settings, false: video specific
};

class CCriticalSection;
class CVideoSettingsLocked
{
public:
  CVideoSettingsLocked(CVideoSettings &vs, CCriticalSection &critSection);
  virtual ~CVideoSettingsLocked() = default;

  CVideoSettingsLocked(CVideoSettingsLocked const &) = delete;
  void operator=(CVideoSettingsLocked const &x) = delete;

  void SetSubtitleStream(int stream);
  void SetSubtitleVisible(bool visible);
  void SetAudioStream(int stream);
  void SetVideoStream(int stream);
  void SetAudioDelay(float delay);
  void SetSubtitleDelay(float delay);

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(int value, bool save);

  void SetViewMode(int mode, float zoom, float par, float shift, bool stretch);
  void SetVolumeAmplification(float amp);

protected:
  CVideoSettings &m_videoSettings;
  CCriticalSection &m_critSection;
};
