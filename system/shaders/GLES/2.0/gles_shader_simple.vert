/*
 *  Copyright (C) 2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#version 100

attribute vec4 m_attrpos;
attribute vec4 m_attrcol;
attribute vec4 m_attrcord0;
attribute vec4 m_attrcord1;
varying vec4 m_cord0;
varying vec4 m_cord1;
varying vec4 m_colour;
uniform mat4 m_matrix;
uniform vec4 m_cordStep;
uniform float m_depth;
uniform vec4 m_unicol;

void main()
{
  gl_Position = m_matrix * m_attrpos;

  // set rendering depth
  // Scaled to keep m_depth = +/-1 off the clip planes (dropped by Mali Utgard)
  gl_Position.z = m_depth * 0.99 * gl_Position.w;
  m_colour    = m_attrcol;
  m_colour.a = clamp(m_attrcol.a * m_unicol.a, 0.0, 1.0);
  m_cord0.xy  = (m_attrcord0.xy - 0.5) * m_cordStep.xy;
  m_cord1     = m_attrcord1;
}
