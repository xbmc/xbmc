/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <vector>

// Not in the sink itself: the FFmpeg headers clash with AVFoundation's AVMediaType
std::vector<uint8_t> BuildEAC3Dec3Box(const uint8_t* data, unsigned int size, int sampleRate);
