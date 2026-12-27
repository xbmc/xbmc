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
uniform float uSharpness; // exp2(-sharpness), computed CPU-side
uniform mediump float m_alpha;
uniform highp vec2 uInSize;

in highp vec2 outPx;
out vec4 fragColor;

const float FSR_RCAS_LIMIT = 0.25 - (1.0 / 16.0);

void main()
{
  ivec2 maxC = ivec2(uInSize) - ivec2(1);
  ivec2 sp = ivec2(floor(outPx));

  // Clamp the three distinct row/column coordinates once; the tap
  // combinations replicate edge texels exactly like CLAMP_TO_EDGE.
  ivec3 xs = clamp(sp.x + ivec3(-1, 0, 1), ivec3(0), ivec3(maxC.x));
  ivec3 ys = clamp(sp.y + ivec3(-1, 0, 1), ivec3(0), ivec3(maxC.y));

  vec3 b = texelFetch(img, ivec2(xs.y, ys.x), 0).rgb;
  vec3 d = texelFetch(img, ivec2(xs.x, ys.y), 0).rgb;
  vec3 e = texelFetch(img, ivec2(xs.y, ys.y), 0).rgb;
  vec3 f = texelFetch(img, ivec2(xs.z, ys.y), 0).rgb;
  vec3 h = texelFetch(img, ivec2(xs.y, ys.z), 0).rgb;

  float bR = b.r, bG = b.g, bB = b.b;
  float dR = d.r, dG = d.g, dB = d.b;
  float eR = e.r, eG = e.g, eB = e.b;
  float fR = f.r, fG = f.g, fB = f.b;
  float hR = h.r, hG = h.g, hB = h.b;

  // Noise detection over luma (FSR_RCAS_DENOISE).
  float bL = bB * 0.5 + (bR * 0.5 + bG);
  float dL = dB * 0.5 + (dR * 0.5 + dG);
  float eL = eB * 0.5 + (eR * 0.5 + eG);
  float fL = fB * 0.5 + (fR * 0.5 + fG);
  float hL = hB * 0.5 + (hR * 0.5 + hG);

  float nz = 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
  float maxL = max(max(max(bL, dL), eL), max(fL, hL));
  float minL = min(min(min(bL, dL), eL), min(fL, hL));
  nz = clamp(abs(nz) / max(maxL - minL, 1.0 / 16384.0), 0.0, 1.0);
  nz = -0.5 * nz + 1.0;

  float mn4R = min(min(min(bR, dR), fR), hR);
  float mn4G = min(min(min(bG, dG), fG), hG);
  float mn4B = min(min(min(bB, dB), fB), hB);
  float mx4R = max(max(max(bR, dR), fR), hR);
  float mx4G = max(max(max(bG, dG), fG), hG);
  float mx4B = max(max(max(bB, dB), fB), hB);

  vec2 peakC = vec2(1.0, -4.0);
  float hitMinR = min(mn4R, eR) / max(4.0 * mx4R, 0.00006103515625);
  float hitMinG = min(mn4G, eG) / max(4.0 * mx4G, 0.00006103515625);
  float hitMinB = min(mn4B, eB) / max(4.0 * mx4B, 0.00006103515625);
  float hitMaxR = (peakC.x - max(mx4R, eR)) / min(4.0 * mn4R + peakC.y, -0.00006103515625);
  float hitMaxG = (peakC.x - max(mx4G, eG)) / min(4.0 * mn4G + peakC.y, -0.00006103515625);
  float hitMaxB = (peakC.x - max(mx4B, eB)) / min(4.0 * mn4B + peakC.y, -0.00006103515625);

  float lobeR = max(-hitMinR, hitMaxR);
  float lobeG = max(-hitMinG, hitMaxG);
  float lobeB = max(-hitMinB, hitMaxB);
  float lobe = max(-FSR_RCAS_LIMIT, min(max(max(lobeR, lobeG), lobeB), 0.0)) * uSharpness;
  lobe *= nz;

  float rcpL = 1.0 / (4.0 * lobe + 1.0);
  float pixR = (lobe * bR + lobe * dR + lobe * hR + lobe * fR + eR) * rcpL;
  float pixG = (lobe * bG + lobe * dG + lobe * hG + lobe * fG + eG) * rcpL;
  float pixB = (lobe * bB + lobe * dB + lobe * hB + lobe * fB + eB) * rcpL;

  fragColor = vec4(pixR, pixG, pixB, m_alpha);
}
