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
#include <optional>
#include <span>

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
 * \brief Reads the messages of an H.264 or HEVC SEI NAL unit, whose syntax is the same in both,
 * one at a time. Allocates nothing.
 *
 * Reading stops at a message that runs past the end of the unit, or whose type or size would
 * overflow a size_t, which isn't returned, and once a byte or less is left, the trailing bits.
 */
class CSeiMessageReader
{
public:
  /*!
   * \param rbsp the unit without its emulation prevention bytes, from its header
   * \param headerSize the size of its NAL unit header (NalHeaderSize())
   */
  CSeiMessageReader(std::span<const uint8_t> rbsp, size_t headerSize);

  /*!
   * \brief Reads the next message
   * \return false once there is none
   */
  bool Next(SeiMessage& message);

private:
  // A value coded as 0xFF bytes, each adding 255, and a last byte. Nothing where the unit ends
  // first, or where the value would overflow a size_t.
  std::optional<size_t> ReadValue();

  std::span<const uint8_t> m_rbsp;
  size_t m_position;
  bool m_done;
};
} // namespace KODI::UTILS::BITSTREAM
