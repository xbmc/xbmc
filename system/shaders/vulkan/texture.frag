#version 450

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Variants: XBMC_FONTS takes the alpha of the texture, XBMC_NOBLEND ignores the colour,
// XBMC_MULTI multiplies a second texture, XBMC_BLENDCOLOR also multiplies the colour

layout(binding = 1) uniform sampler2D texSampler0;
#if defined(XBMC_MULTI)
layout(binding = 2) uniform sampler2D texSampler1;
#endif

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragTexCoord0;
#if defined(XBMC_MULTI)
layout(location = 2) in vec2 fragTexCoord1;
#endif

layout(location = 0) out vec4 outColor;

void main() {
#if defined(XBMC_FONTS)
    outColor.rgb = fragColor.rgb;
    outColor.a = texture(texSampler0, fragTexCoord0).a * fragColor.a;
#elif defined(XBMC_MULTI)
    outColor = texture(texSampler0, fragTexCoord0) * texture(texSampler1, fragTexCoord1);
#if defined(XBMC_BLENDCOLOR)
    outColor *= fragColor;
#endif
#elif defined(XBMC_NOBLEND)
    outColor = texture(texSampler0, fragTexCoord0);
#else
    outColor = texture(texSampler0, fragTexCoord0) * fragColor;
#endif
}
