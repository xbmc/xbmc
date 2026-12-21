/*
 *  Copyright (C) 2019 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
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

void main ()
{
  vec3 rgb = texture2D(m_samp0, m_cord0.xy).rgb;

#if defined(KODI_LIMITED_RANGE)
  rgb *= (235.0 - 16.0) / 255.0;
  rgb += 16.0 / 255.0;
#endif

  rgb.rgb *= m_sdrPeak;

  gl_FragColor = vec4(rgb, 1.0);
}
