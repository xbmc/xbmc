/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

class CDVDStreamInfo;
class CHDRCapabilities;

namespace KODI::DEBUG_HDR
{
//! The HDR line of the debug overlay: the stream's HDR format with its Dolby Vision configuration
//! and light levels, then on a second line where its HDR goes, e.g.
//! "Dolby Vision P8.1 L6, HDR10 base · MaxCLL 1000 / MaxFALL 400 nits · mastering 1000 /
//! 0.005 nits, P3" and "output: HDR10 to the display, decoder amc-hevc · display: HDR10, HLG"
std::string Describe(const CDVDStreamInfo& hints,
                     const std::string& decoderName,
                     bool hardwareDecoder,
                     const CHDRCapabilities& display);
} // namespace KODI::DEBUG_HDR
