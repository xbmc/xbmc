#version 310 es

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

in vec4 m_attrpos;
in vec2 m_attrcord;
out vec2 outPx;
uniform mat4 m_proj;
uniform mat4 m_model;
uniform mat4 m_quad;
uniform vec2 m_outSize;

void main()
{
  mat4 mvp = m_proj * m_model;
  gl_Position = mvp * (m_quad * m_attrpos);
  gl_Position.z = -1. * gl_Position.w;
  outPx = m_attrcord * m_outSize;
}
