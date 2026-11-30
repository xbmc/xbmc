/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GameSettings.h"

#include <utility>

using namespace KODI;

CGameSettings &CGameSettings::operator=(const CGameSettings &rhs)
{
  if (this != &rhs)
  {
    m_videoFilter = rhs.m_videoFilter;
    m_shaderParameters = rhs.m_shaderParameters;
    m_videoFilterRevision = rhs.m_videoFilterRevision;
    m_stretchMode = rhs.m_stretchMode;
    m_rotationDegCCW = rhs.m_rotationDegCCW;
    m_bezelEnabled = rhs.m_bezelEnabled;
  }
  return *this;
}

void CGameSettings::Reset()
{
  m_videoFilter.clear();
  m_shaderParameters.clear();
  m_stretchMode = RETRO::STRETCHMODE::Normal;
  m_rotationDegCCW = 0;
  m_bezelEnabled = true;
}

bool CGameSettings::operator==(const CGameSettings &rhs) const
{
  return m_videoFilter == rhs.m_videoFilter && m_stretchMode == rhs.m_stretchMode &&
         m_rotationDegCCW == rhs.m_rotationDegCCW && m_bezelEnabled == rhs.m_bezelEnabled;
}

void CGameSettings::SetVideoFilter(std::string_view videoFilter)
{
  if (videoFilter != m_videoFilter)
  {
    m_videoFilter = videoFilter;
    m_shaderParameters.clear();
    SetChanged();
  }
}

void CGameSettings::ReloadVideoFilter()
{
  ++m_videoFilterRevision;
  SetChanged();
}

void CGameSettings::SetShaderParameters(std::map<std::string, float, std::less<>> parameters)
{
  if (parameters != m_shaderParameters)
  {
    m_shaderParameters = std::move(parameters);
    SetChanged();
  }
}

void CGameSettings::SetStretchMode(RETRO::STRETCHMODE stretchMode)
{
  if (stretchMode != m_stretchMode)
  {
    m_stretchMode = stretchMode;
    SetChanged();
  }
}

void CGameSettings::SetRotationDegCCW(unsigned int rotation)
{
  if (rotation != m_rotationDegCCW)
  {
    m_rotationDegCCW = rotation;
    SetChanged();
  }
}

void CGameSettings::SetBezelEnabled(bool enabled)
{
  if (enabled != m_bezelEnabled)
  {
    m_bezelEnabled = enabled;
    SetChanged();
  }
}
