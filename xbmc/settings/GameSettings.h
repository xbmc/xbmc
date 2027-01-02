/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/GameSettings.h"
#include "utils/Observer.h"

#include <map>
#include <string>
#include <string_view>

class CGameSettings : public Observable
{
public:
  CGameSettings() { Reset(); }
  CGameSettings(const CGameSettings &other) { *this = other; }

  CGameSettings &operator=(const CGameSettings &rhs);

  // Restore game settings to default
  void Reset();

  bool operator==(const CGameSettings& rhs) const;

  const std::string &VideoFilter() const { return m_videoFilter; }
  void SetVideoFilter(std::string_view videoFilter);

  // Values that replace the video filter's own parameters, by parameter ID,
  // until another filter is chosen. They aren't saved with the game's settings.
  const std::map<std::string, float, std::less<>>& ShaderParameters() const
  {
    return m_shaderParameters;
  }
  void SetShaderParameters(std::map<std::string, float, std::less<>> parameters);

  // Raised when the video filter's file changed, so it's read again
  unsigned int VideoFilterRevision() const { return m_videoFilterRevision; }
  void ReloadVideoFilter();

  KODI::RETRO::STRETCHMODE StretchMode() const { return m_stretchMode; }
  void SetStretchMode(KODI::RETRO::STRETCHMODE stretchMode);

  unsigned int RotationDegCCW() const { return m_rotationDegCCW; }
  void SetRotationDegCCW(unsigned int rotation);

  bool BezelEnabled() const { return m_bezelEnabled; }
  void SetBezelEnabled(bool enabled);

private:
  // Video settings
  std::string m_videoFilter;
  std::map<std::string, float, std::less<>> m_shaderParameters;
  unsigned int m_videoFilterRevision{0};
  KODI::RETRO::STRETCHMODE m_stretchMode;
  unsigned int m_rotationDegCCW;
  bool m_bezelEnabled;
};
