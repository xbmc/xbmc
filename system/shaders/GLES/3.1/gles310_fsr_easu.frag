#version 310 es

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 *
 * The scaling algorithm is ported from the MIT-licensed AMD
 * FidelityFX Super Resolution 1.0 reference implementation
 * (ffx_fsr1.h):
 *
 * Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

precision mediump float;
precision highp int;

uniform mediump sampler2D img;
uniform highp vec4 uCon0;
uniform mediump float uBilinearLimit;
uniform mediump float m_alpha;

in highp vec2 outPx;
out vec4 fragColor;

float ASatF1(float a)
{
  return clamp(a, 0.0, 1.0);
}

float luma(vec3 c)
{
  return dot(c, vec3(0.5, 1.0, 0.5));
}

// Accumulate one tap: anisotropic lanczos-ish weight along the edge direction.
void fsrEasuTap(inout vec3 aC, inout float aW, vec2 off, vec2 axisX, vec2 axisY, float lob, float clp, vec3 c)
{
  vec2 v = vec2(dot(off, axisX), dot(off, axisY));
  float d2 = dot(v, v);
  d2 = min(d2, clp);
  float wB = (2.0 / 5.0) * d2 - 1.0;
  float wA = lob * d2 - 1.0;
  wB *= wB;
  wA *= wA;
  wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
  float w = wB * wA;
  aC += c * w;
  aW += w;
}

// Accumulate edge direction and length from one bilinear quadrant.
void fsrEasuSet(inout vec2 dir, inout float len, vec2 pp,
                bool biS, bool biT, bool biU, bool biV,
                float lA, float lB, float lC, float lD, float lE)
{
  float w = 0.0;
  if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
  if (biT) w = pp.x * (1.0 - pp.y);
  if (biU) w = (1.0 - pp.x) * pp.y;
  if (biV) w = pp.x * pp.y;

  float dc = lD - lC;
  float cb = lC - lB;
  float lenX = max(abs(dc), abs(cb));
  lenX = 1.0 / max(lenX, 1.0 / 16384.0);
  float dirX = lD - lB;
  dir.x += dirX * w;
  lenX = ASatF1(abs(dirX) * lenX);
  lenX *= lenX;
  len += lenX * w;

  float ec = lE - lC;
  float ca = lC - lA;
  float lenY = max(abs(ec), abs(ca));
  lenY = 1.0 / max(lenY, 1.0 / 16384.0);
  float dirY = lE - lA;
  dir.y += dirY * w;
  lenY = ASatF1(abs(dirY) * lenY);
  lenY *= lenY;
  len += lenY * w;
}

void main()
{
  highp vec2 src = floor(outPx) * uCon0.xy + uCon0.zw;
  highp vec2 pp = fract(src);
  ivec2 base = ivec2(floor(src));

  // The 12 taps use only four distinct row and column coordinates. Clamping
  // those eight values once reproduces CLAMP_TO_EDGE exactly — border taps
  // replicate edge texels — at a fraction of the cost of clamping every tap.
  ivec2 maxC = textureSize(img, 0) - ivec2(1);
  ivec4 xs = clamp(base.x + ivec4(-1, 0, 1, 2), ivec4(0), ivec4(maxC.x));
  ivec4 ys = clamp(base.y + ivec4(-1, 0, 1, 2), ivec4(0), ivec4(maxC.y));

  vec3 f = texelFetch(img, ivec2(xs.y, ys.y), 0).rgb;
  vec3 g = texelFetch(img, ivec2(xs.z, ys.y), 0).rgb;
  vec3 j = texelFetch(img, ivec2(xs.y, ys.z), 0).rgb;
  vec3 k = texelFetch(img, ivec2(xs.z, ys.z), 0).rgb;
  vec3 min4 = min(min(f, g), min(j, k));
  vec3 max4 = max(max(f, g), max(j, k));

  // The deringing clamp fixes the result regardless of the outer taps.
  if (all(equal(min4, max4)))
  {
    fragColor = vec4(min4, m_alpha);
    return;
  }

  // Below the contrast limit EASU converges to bilinear, so skip the outer
  // taps. Compressed video noise sits in this band, which makes the limit an
  // effective quality-preserving throttle on weak GPUs.
  vec3 delta = max4 - min4;
  if (max(delta.r, max(delta.g, delta.b)) < uBilinearLimit)
  {
    fragColor = vec4(mix(mix(f, g, pp.x), mix(j, k, pp.x), pp.y), m_alpha);
    return;
  }

  vec3 b = texelFetch(img, ivec2(xs.y, ys.x), 0).rgb;
  vec3 c = texelFetch(img, ivec2(xs.z, ys.x), 0).rgb;
  vec3 i = texelFetch(img, ivec2(xs.x, ys.z), 0).rgb;
  vec3 e = texelFetch(img, ivec2(xs.x, ys.y), 0).rgb;
  vec3 l = texelFetch(img, ivec2(xs.w, ys.z), 0).rgb;
  vec3 h = texelFetch(img, ivec2(xs.w, ys.y), 0).rgb;
  vec3 o = texelFetch(img, ivec2(xs.z, ys.w), 0).rgb;
  vec3 n = texelFetch(img, ivec2(xs.y, ys.w), 0).rgb;

  vec2 dir = vec2(0.0);
  float len = 0.0;

  fsrEasuSet(dir, len, pp, true,  false, false, false, luma(b), luma(e), luma(f), luma(g), luma(j));
  fsrEasuSet(dir, len, pp, false, true,  false, false, luma(c), luma(f), luma(g), luma(h), luma(k));
  fsrEasuSet(dir, len, pp, false, false, true,  false, luma(f), luma(i), luma(j), luma(k), luma(n));
  fsrEasuSet(dir, len, pp, false, false, false, true,  luma(g), luma(j), luma(k), luma(l), luma(o));

  highp vec2 highpDir = dir;
  highp float dirR = dot(highpDir, highpDir);
  dir = dirR < (1.0 / 32768.0) ? vec2(1.0, 0.0) : dir * inversesqrt(dirR);
  len = len * 0.5;
  len *= len;

  float stretch = (dir.x * dir.x + dir.y * dir.y) * (1.0 / max(abs(dir.x), abs(dir.y)));
  vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
  vec2 axisX = dir * len2.x;
  vec2 axisY = vec2(-dir.y, dir.x) * len2.y;
  float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
  float clp = 1.0 / lob;

  vec3 aC = vec3(0.0);
  float aW = 0.0;
  fsrEasuTap(aC, aW, vec2( 0.0, -1.0) - pp, axisX, axisY, lob, clp, b);
  fsrEasuTap(aC, aW, vec2( 1.0, -1.0) - pp, axisX, axisY, lob, clp, c);
  fsrEasuTap(aC, aW, vec2(-1.0,  1.0) - pp, axisX, axisY, lob, clp, i);
  fsrEasuTap(aC, aW, vec2( 0.0,  1.0) - pp, axisX, axisY, lob, clp, j);
  fsrEasuTap(aC, aW, vec2( 0.0,  0.0) - pp, axisX, axisY, lob, clp, f);
  fsrEasuTap(aC, aW, vec2(-1.0,  0.0) - pp, axisX, axisY, lob, clp, e);
  fsrEasuTap(aC, aW, vec2( 1.0,  1.0) - pp, axisX, axisY, lob, clp, k);
  fsrEasuTap(aC, aW, vec2( 2.0,  1.0) - pp, axisX, axisY, lob, clp, l);
  fsrEasuTap(aC, aW, vec2( 2.0,  0.0) - pp, axisX, axisY, lob, clp, h);
  fsrEasuTap(aC, aW, vec2( 1.0,  0.0) - pp, axisX, axisY, lob, clp, g);
  fsrEasuTap(aC, aW, vec2( 1.0,  2.0) - pp, axisX, axisY, lob, clp, o);
  fsrEasuTap(aC, aW, vec2( 0.0,  2.0) - pp, axisX, axisY, lob, clp, n);

  vec3 pix = min(max4, max(min4, aC / vec3(aW)));
  fragColor = vec4(pix, m_alpha);
}
