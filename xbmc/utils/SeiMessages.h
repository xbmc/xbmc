/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace KODI::UTILS::BITSTREAM
{
struct SeiMessage
{
  size_t payloadType{0};
  size_t payloadSize{0};
  //! Where the message, its payloadType, and its payload begin in the unit
  size_t messageOffset{0};
  size_t payloadOffset{0};
};

/*!
 * \brief Reads the messages of an H.264 or HEVC SEI NAL unit, whose syntax is the same in both.
 *
 * Reading stops at a message that runs past the end of the unit, or whose type or size would
 * overflow a size_t, which isn't returned, and once a byte or less is left, the trailing bits.
 *
 * \param rbsp the unit without its emulation prevention bytes, from its header
 * \param headerSize the size of its NAL unit header (NalHeaderSize())
 */
std::vector<SeiMessage> ReadSeiMessages(std::span<const uint8_t> rbsp, size_t headerSize);
} // namespace KODI::UTILS::BITSTREAM
