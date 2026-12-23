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
attribute vec4 m_attrcol;
attribute vec4 m_attrcord0;
attribute vec4 m_attrcord1;
attribute vec4 m_attrsnap;
varying vec4 m_cord0;
varying vec4 m_cord1;
varying lowp vec4 m_colour;
uniform mat4 m_matrix;
uniform mat4 m_coord0Matrix;
uniform float m_depth;
uniform mat4 m_gui;
uniform float m_snap;
uniform vec4 m_quadRect;
uniform vec4 m_quadClip;
uniform vec2 m_texSwap;

void main ()
{
  vec4 pos = m_attrpos;
  vec4 cord0 = m_attrcord0;
  vec4 cord1 = m_attrcord1;
  if (m_snap > 0.0)
  {
    // CGUITexture quads, clipped and rounded like its CPU path. m_attrpos is a corner and
    // m_attrsnap the opposite corner of the quad, each as a fraction of the texture's rectangle
    // m_quadRect (x, y, width, height) in xy plus an offset in zw. cord.xy holds the texture
    // coordinates at this corner and cord.zw at the opposite one; m_texSwap flags textures whose
    // coordinates run along the other axis.
    vec2 p = m_quadRect.xy + m_attrpos.xy * m_quadRect.zw + m_attrpos.zw;
    vec2 q = m_quadRect.xy + m_attrsnap.xy * m_quadRect.zw + m_attrsnap.zw;
    vec2 pc = clamp(p, m_quadClip.xy, m_quadClip.zw);
    vec2 qc = clamp(q, m_quadClip.xy, m_quadClip.zw);
    vec2 t = (pc - p) / (q - p);
    cord0 = vec4(m_attrcord0.xy + (m_texSwap.x > 0.0 ? t.yx : t) * (m_attrcord0.zw - m_attrcord0.xy), 0.0, 1.0);
    cord1 = vec4(m_attrcord1.xy + (m_texSwap.y > 0.0 ? t.yx : t) * (m_attrcord1.zw - m_attrcord1.xy), 0.0, 1.0);

    // Round to whole pixels, unless m_snap is 2 for a texture that keeps subpixel positions (then
    // only the depth is rounded). A corner right of or below the opposite corner is pushed one pixel
    // further if no pixel centre lies between them on that axis, so that thin quads never vanish.
    pos = m_gui * vec4(pc, 0.0, 1.0);
    vec2 opposite = (m_gui * vec4(qc, 0.0, 1.0)).xy;
    vec2 push = all(notEqual(pc, qc)) ? vec2(greaterThan(pos.xy, opposite)) : vec2(0.0);
    if (m_snap < 1.5)
    {
      pos.xy = floor(pos.xy + 0.5);
      opposite = floor(opposite + 0.5);
    }
    pos.z = floor(pos.z + 0.5);
    pos.xy += vec2(equal(ceil(pos.xy - 0.5), ceil(opposite - 0.5))) * push;
  }
  else
  {
    pos = m_gui * pos;
    cord0 = m_coord0Matrix * cord0;
  }

  gl_Position = m_matrix * pos;
  // Scaled to keep m_depth = +/-1 off the clip planes (dropped by Mali Utgard)
  gl_Position.z = m_depth * 0.99 * gl_Position.w;
  m_colour = m_attrcol;
  m_cord0 = cord0;
  m_cord1 = cord1;
}
