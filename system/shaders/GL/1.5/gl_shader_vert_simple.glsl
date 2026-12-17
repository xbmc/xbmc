/*
 *  Copyright (C) 2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#version 150

in vec3 m_attrpos;
in vec4 m_attrcol;
in vec2 m_attrcord0;
in vec2 m_attrcord1;
out vec2 m_cord0;
out vec2 m_cord1;
out vec4 m_colour;
uniform mat4 m_matrix;
uniform float m_depth;
uniform vec4 m_unicol;

void main ()
{
  gl_Position = m_matrix * vec4(m_attrpos, 1.);
  gl_Position.z = m_depth * gl_Position.w;
  m_colour = m_attrcol;
  m_colour.a = clamp(m_attrcol.a * m_unicol.a, 0.0, 1.0);
  m_cord0 = m_attrcord0;
  m_cord1 = m_attrcord1;
}
