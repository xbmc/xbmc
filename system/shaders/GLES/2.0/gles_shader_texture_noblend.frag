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

precision mediump float;
uniform sampler2D m_samp0;
#ifdef GL_FRAGMENT_PRECISION_HIGH
varying highp vec4 m_cord0;
#else
varying vec4 m_cord0;
#endif
uniform float m_sdrPeak;
uniform float m_pma;
uniform float m_sqrtAlpha;

void main ()
{
  vec4 rgb;

  rgb = texture2D(m_samp0, m_cord0.xy);

#if defined(KODI_LIMITED_RANGE)
  rgb.rgb *= (235.0 - 16.0) / 255.0;
  rgb.rgb += mix(1.0, rgb.a, m_pma) * 16.0 / 255.0;
#endif

  rgb.rgb *= m_sdrPeak;

  rgb.a = mix(rgb.a, sqrt(rgb.a), m_sqrtAlpha);

  gl_FragColor = rgb;
}
