/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

class CHDRCapabilities
{
public:
  CHDRCapabilities() = default;
  ~CHDRCapabilities() = default;

  bool SupportsHDR10() const { return m_hdr10; }
  bool SupportsHLG() const { return m_hlg; }
  bool SupportsHDR10Plus() const { return m_hdr10_plus; }
  bool SupportsDolbyVision() const { return m_dolby_vision; }

  void SetHDR10() { m_hdr10 = true; }
  void SetHLG() { m_hlg = true; }
  void SetHDR10Plus() { m_hdr10_plus = true; }
  void SetDolbyVision() { m_dolby_vision = true; }

  //! Luminance in nits of the brightest light the display wants, or 0 if it
  //! doesn't say
  float GetMaxLuminance() const { return m_max_luminance; }
  void SetMaxLuminance(float nits) { m_max_luminance = nits; }

  //! Likewise of the brightest average of a picture, and of the darkest light
  float GetMaxAverageLuminance() const { return m_max_average_luminance; }
  void SetMaxAverageLuminance(float nits) { m_max_average_luminance = nits; }
  float GetMinLuminance() const { return m_min_luminance; }
  void SetMinLuminance(float nits) { m_min_luminance = nits; }

private:
  bool m_hdr10 = false;
  bool m_hlg = false;
  bool m_hdr10_plus = false;
  bool m_dolby_vision = false;
  float m_max_luminance = 0.0f;
  float m_max_average_luminance = 0.0f;
  float m_min_luminance = 0.0f;
};
