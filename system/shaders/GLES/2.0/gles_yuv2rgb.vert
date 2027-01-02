/*
 *      Copyright (C) 2010-2013 Team XBMC
 *      http://xbmc.org
 *
 *  This Program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2, or (at your option)
 *  any later version.
 *
 *  This Program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with XBMC; see the file COPYING.  If not, see
 *  <http://www.gnu.org/licenses/>.
 *
 */

#version 100

attribute vec4 m_attrpos;
attribute vec2 m_attrcordY;
attribute vec2 m_attrcordU;
attribute vec2 m_attrcordV;
varying vec2 m_cordY;
varying vec2 m_cordU;
varying vec2 m_cordV;
uniform mat4 m_proj;
uniform mat4 m_model;
uniform mat4 m_quad;
uniform vec4 m_texRectY;
uniform vec4 m_texRectU;
uniform vec4 m_texRectV;

void main ()
{
  mat4 mvp = m_proj * m_model;
  gl_Position = mvp * (m_quad * m_attrpos);
  // Same depth as m_depth = -1 in gles_shader.vert
  gl_Position.z = -0.99 * gl_Position.w;
  m_cordY = m_texRectY.xy + m_attrcordY * m_texRectY.zw;
  m_cordU = m_texRectU.xy + m_attrcordU * m_texRectU.zw;
  m_cordV = m_texRectV.xy + m_attrcordV * m_texRectV.zw;
}
