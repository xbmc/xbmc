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
#include <vector>

namespace KODI::UTILS::BITSTREAM
{
enum class NalCodec
{
  H264,
  HEVC,
};

//! The size of a NAL unit header: one byte for H.264, two for HEVC
constexpr size_t NalHeaderSize(NalCodec codec)
{
  return codec == NalCodec::H264 ? 1 : 2;
}

//! Whether a NAL unit of this type is a picture a decoder can start at without what came before:
//! an IDR picture of H.264, an IRAP picture of HEVC (BLA, IDR, CRA and the reserved types 22-23)
bool IsIrap(NalCodec codec, uint8_t type);

struct NalUnit
{
  //! The unit from its header, as it is framed: with start codes, up to the next start code, so
  //! it may end in the zero bytes before a start code (see WithoutTrailingZeros())
  std::span<const uint8_t> data;
  //! Where the unit's start code or size begins in the packet
  size_t offset{0};
  //! The header's fields, 0 where the unit is too short to hold them
  uint8_t type{0};
  bool forbiddenBit{false};
  uint8_t layerId{0}; //!< HEVC nuh_layer_id
  uint8_t temporalIdPlus1{0}; //!< HEVC nuh_temporal_id_plus1
};

/*!
 * \brief Reads the NAL units of a packet or extradata of H.264 or HEVC, framed by start codes or
 * by big-endian sizes of 1 to 4 bytes, as avcC and hvcC records give them. Yields every unit, an
 * empty one included, such as between two start codes; which to use is the caller's rule. A start
 * code that ends the data, with no byte after it, ends the reading instead. Allocates nothing.
 */
class CNalUnitReader
{
public:
  /*!
   * \param lengthSize the size of the units' sizes, 0 for start codes
   */
  CNalUnitReader(NalCodec codec, std::span<const uint8_t> data, unsigned int lengthSize);

  /*!
   * \brief Reads the next unit
   * \return false at the end of the data, or where it can't be framed (see Error())
   */
  bool Next(NalUnit& unit);

  /*!
   * \brief Whether reading stopped where the data can't be framed: a size cut short or past the
   * end of the data, or, with start codes, data holding none with a byte after it
   */
  bool Error() const { return m_error; }

  //! Where reading stopped, or the next unit's start code or size begins
  size_t Position() const { return m_position; }

private:
  NalCodec m_codec;
  std::span<const uint8_t> m_data;
  unsigned int m_lengthSize;
  size_t m_position{0};
  bool m_started{false};
  bool m_error{false};
};

//! A unit without the zero bytes that may follow it before the next start code
std::span<const uint8_t> WithoutTrailingZeros(std::span<const uint8_t> data);

/*!
 * \brief The first start code (00 00 01) from p with at least one byte after it before end, as
 * FFmpeg's nal_find_startcode_internal() (libavformat/nal.c) finds it, a word at a time
 * \return its first byte, or end when there is none
 */
const uint8_t* FindStartCode(const uint8_t* p, const uint8_t* end);

//! The size of the NAL unit sizes an avcC record gives (lengthSizeMinusOne + 1), when it is long
//! enough to give it
std::optional<unsigned int> AvcCLengthSize(std::span<const uint8_t> avcC);

//! The size of the NAL unit sizes an hvcC record gives (lengthSizeMinusOne + 1), when it is long
//! enough to give it
std::optional<unsigned int> HvcCLengthSize(std::span<const uint8_t> hvcC);

/*!
 * \brief Removes the emulation prevention bytes (a 0x03 after two zero bytes) from a NAL unit
 * \param headerSize the bytes at its start that are copied as they are, its header
 * \param[out] rbsp the unit without them; cleared first
 */
void RemoveEmulationPrevention(std::span<const uint8_t> nal,
                               size_t headerSize,
                               std::vector<uint8_t>& rbsp);

/*!
 * \brief Inserts emulation prevention bytes into a NAL unit in place, a 0x03 before each byte of 0
 * to 3 that follows two zero bytes, as an encoder does. Allocates only where the unit has too
 * little capacity for them, as it seldom has after an SEI message is taken out of it.
 * \param[in,out] nal the unit's RBSP, then the unit
 * \param headerSize the bytes at its start that are left as they are, its header
 */
void AddEmulationPrevention(std::vector<uint8_t>& nal, size_t headerSize);
} // namespace KODI::UTILS::BITSTREAM
