/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/GameSettings.h"
#include "cores/RetroPlayer/shaders/ShaderTypes.h"

#include <string>
#include <string_view>
#include <utility>

namespace KODI
{
namespace RETRO
{
/*!
 * \brief Video settings provided by the rendering system
 */
class CRenderVideoSettings
{
public:
  CRenderVideoSettings() { Reset(); }

  void Reset();

  bool operator==(const CRenderVideoSettings& rhs) const;
  bool operator!=(const CRenderVideoSettings& rhs) const { return !(*this == rhs); }
  bool operator<(const CRenderVideoSettings& rhs) const;
  bool operator>(const CRenderVideoSettings& rhs) const { return !(*this == rhs || *this < rhs); }

  /*!
   * \brief Get a string representation of the video filter parameters
   */
  std::string GetVideoFilter() const;
  void SetVideoFilter(const std::string& videoFilter);

  SCALINGMETHOD GetScalingMethod() const { return m_scalingMethod; }
  void SetScalingMethod(SCALINGMETHOD method) { m_scalingMethod = method; }

  STRETCHMODE GetRenderStretchMode() const { return m_stretchMode; }
  void SetRenderStretchMode(STRETCHMODE mode) { m_stretchMode = mode; }

  const std::string& GetShaderPreset() const { return m_shaderPreset; }
  void SetShaderPreset(std::string_view shaderPreset) { m_shaderPreset = shaderPreset; }
  void ResetShaderPreset();

  unsigned int GetRenderRotation() const { return m_rotationDegCCW; }
  void SetRenderRotation(unsigned int rotationDegCCW) { m_rotationDegCCW = rotationDegCCW; }

  /*!
   * \brief Values for the shader preset's parameters, by parameter ID, that
   * replace the preset's own
   */
  const SHADER::ShaderParameterMap& GetShaderParameters() const { return m_shaderParameters; }
  void SetShaderParameters(SHADER::ShaderParameterMap parameters)
  {
    m_shaderParameters = std::move(parameters);
  }

  /*!
   * \brief Raised when the shader preset's file changed, so it's read again
   */
  unsigned int GetShaderPresetRevision() const { return m_shaderPresetRevision; }
  void SetShaderPresetRevision(unsigned int revision) { m_shaderPresetRevision = revision; }

private:
  bool UsesShaderPreset() const;

  SCALINGMETHOD m_scalingMethod;
  STRETCHMODE m_stretchMode;
  unsigned int m_rotationDegCCW;
  std::string m_shaderPreset;
  SHADER::ShaderParameterMap m_shaderParameters;
  unsigned int m_shaderPresetRevision{0};
};
} // namespace RETRO
} // namespace KODI
