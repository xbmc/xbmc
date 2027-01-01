/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DolbyVisionRpu.h"

#include "utils/BitReader.h"
#include "utils/Crc32.h"

#include <bit>
#include <cstring>
#include <span>
#include <utility>

#ifdef HAVE_LIBDOVI
#include <libdovi/rpu_parser.h>
#endif

namespace
{
constexpr uint8_t NAL_HEADER[] = {0x7C, 0x01};

// Skips from vdr_bit_depth_minus8 up to the first extension block, which is byte aligned
bool SkipToExtensionBlocks(CBitReader& reader, unsigned int blBitDepth, unsigned int coefBits)
{
  const auto skipCoefficients = [&](unsigned int count)
  {
    for (unsigned int i = 0; i < count; ++i)
    {
      reader.SkipSE();
      reader.SkipBits(coefBits);
    }
  };

  reader.SkipUE(); // vdr_bit_depth_minus8
  reader.SkipBits(1); // spatial_resampling_filter_flag
  const bool compressedDm = reader.ReadBits(3) == 1;
  reader.SkipBits(1); // el_spatial_resampling_filter_flag
  const bool disableResidual = reader.ReadBits(1);
  const bool hasDm = reader.ReadBits(1);
  const bool usePreviousRpu = reader.ReadBits(1);
  if (!disableResidual || !hasDm || usePreviousRpu)
    return false;

  reader.SkipUE(); // vdr_rpu_id
  reader.SkipUE(); // mapping_color_space
  reader.SkipUE(); // mapping_chroma_format_idc

  unsigned int pieces[3];
  for (auto& count : pieces)
  {
    count = reader.ReadUE(7) + 1;
    reader.SkipBits((count + 1) * blBitDepth);
  }
  reader.SkipUE(); // num_x_partitions_minus1
  reader.SkipUE(); // num_y_partitions_minus1

  for (const auto count : pieces)
  {
    for (unsigned int i = 0; i < count; ++i)
    {
      if (reader.ReadUE(1) == 0) // polynomial
      {
        const unsigned int order = reader.ReadUE(1) + 1;
        if (order == 1 && reader.ReadBits(1)) // linear_interp_flag
          return false;
        skipCoefficients(order + 1);
      }
      else // MMR
      {
        const unsigned int order = reader.ReadBits(2) + 1;
        skipCoefficients(1 + order * 7);
      }
    }
  }

  reader.SkipUE(); // affected_dm_metadata_id
  reader.SkipUE(); // current_dm_metadata_id
  reader.SkipUE(); // scene_refresh_flag
  if (!compressedDm)
    reader.SkipBits(9 * 16 + 3 * 32 + 9 * 16 + 3 * 16 + 32 + 5 + 3 * 2 + 2 * 12 + 10);

  return reader.ReadUE() > 0 && !reader.Error(); // num_ext_blocks
}

// The Xbox Dolby Vision effect shows wrong colours when the reserved bits of ext_mapping_idc, which
// is coded in the upper byte of el_bit_depth_minus8, are set.
void ClearReservedExtMappingBits(std::vector<uint8_t>& rpu)
{
  constexpr uint32_t RESERVED_BITS = 0xE000;
  constexpr size_t TRAILER_SIZE = 5; // CRC32 and the final 0x80

  CBitReader reader{std::span<const uint8_t>(rpu)};
  reader.SkipBits(8 + 6); // prefix, rpu_type
  const uint32_t format = reader.ReadBits(11);
  reader.SkipBits(4 + 4); // vdr_rpu_profile, vdr_rpu_level
  const bool hasSequenceInfo = reader.ReadBits(1);
  reader.SkipBits(1); // chroma_resampling_explicit_filter_flag
  const uint32_t coefficientType = reader.ReadBits(2);
  if (!hasSequenceInfo || (format & 0x700) || coefficientType != 0)
    return;
  const uint32_t coefBits = reader.ReadUE(32);
  reader.SkipBits(2 + 1); // vdr_rpu_normalized_idc, bl_video_full_range_flag
  const uint32_t blBitDepth = reader.ReadUE(8) + 8;

  const size_t fieldStart = reader.Position();
  const uint32_t field = reader.ReadUE(0xFFFF);
  const size_t fieldEnd = reader.Position();
  if (reader.Error() || !(field & RESERVED_BITS) ||
      !SkipToExtensionBlocks(reader, blBitDepth, coefBits))
    return;

  const size_t headerEnd = reader.Position();
  const size_t blocksStart = (headerEnd + 7) / 8;
  size_t size = rpu.size();
  while (size > 0 && rpu[size - 1] == 0)
    --size;
  if (size < blocksStart + TRAILER_SIZE || rpu[size - 1] != 0x80)
    return;

  std::vector<uint8_t> fixed;
  fixed.reserve(size);
  size_t bitCount = 0;
  const auto writeBits = [&](uint32_t value, unsigned int count)
  {
    while (count-- > 0)
    {
      if (bitCount % 8 == 0)
        fixed.push_back(0);
      fixed.back() |= ((value >> count) & 1) << (7 - bitCount++ % 8);
    }
  };
  const auto copyBits = [&](size_t begin, size_t end)
  {
    CBitReader source{std::span<const uint8_t>(rpu)};
    source.SkipBits(begin);
    for (; begin < end; ++begin)
      writeBits(source.ReadBits(1), 1);
  };

  copyBits(0, fieldStart);
  const uint32_t code = (field & ~RESERVED_BITS) + 1;
  writeBits(code, 2 * std::bit_width(code) - 1);
  copyBits(fieldEnd, headerEnd);
  fixed.insert(fixed.end(), rpu.begin() + blocksStart, rpu.begin() + size - TRAILER_SIZE);

  Crc32 crc;
  crc.Compute(reinterpret_cast<const char*>(fixed.data()) + 1, fixed.size() - 1);
  bitCount = 0;
  writeBits(crc, 32);
  fixed.push_back(0x80);
  rpu = std::move(fixed);
}

#ifdef HAVE_LIBDOVI
constexpr uint8_t RPU_PREFIX = 0x19;

bool ReadLeb128(const uint8_t* data, size_t size, size_t& pos, uint64_t& value)
{
  value = 0;
  for (int i = 0; i < 8 && pos < size; ++i)
  {
    const uint8_t byte = data[pos++];
    value |= static_cast<uint64_t>(byte & 0x7F) << (i * 7);
    if (!(byte & 0x80))
      return true;
  }
  return false;
}

// The T.35 payload carries the RPU in an EMDF container, which libdovi unwraps.
std::vector<uint8_t> ParseAv1T35(const uint8_t* data, size_t size)
{
  DoviRpuOpaque* parsed = dovi_parse_itu_t35_dovi_metadata_obu(data, size);
  const DoviData* written = dovi_rpu_get_error(parsed) ? nullptr : dovi_write_rpu(parsed);
  std::vector<uint8_t> nal;
  if (written && written->len)
  {
    nal.assign(std::begin(NAL_HEADER), std::end(NAL_HEADER));
    if (written->data[0] != RPU_PREFIX)
      nal.push_back(RPU_PREFIX);
    nal.insert(nal.end(), written->data, written->data + written->len);
  }
  if (written)
    dovi_data_free(written);
  dovi_rpu_free(parsed);
  return nal;
}
#endif
} // namespace

namespace KODI::UTILS::DOLBYVISION
{
std::vector<uint8_t> HevcRpuToNal(const uint8_t* data, size_t size)
{
  std::vector<uint8_t> rpu;
  rpu.reserve(size);
  int zeros = 0;
  for (size_t i = 0; i < size; ++i)
  {
    if (zeros >= 2 && data[i] == 0x03)
    {
      zeros = 0;
      continue;
    }
    zeros = data[i] == 0 ? zeros + 1 : 0;
    rpu.push_back(data[i]);
  }
  ClearReservedExtMappingBits(rpu);

  std::vector<uint8_t> nal(std::begin(NAL_HEADER), std::end(NAL_HEADER));
  nal.insert(nal.end(), rpu.begin(), rpu.end());
  return nal;
}

std::vector<uint8_t> ExtractAv1Rpu([[maybe_unused]] const uint8_t* data,
                                   [[maybe_unused]] size_t size)
{
#ifdef HAVE_LIBDOVI
  constexpr int OBU_METADATA = 5;
  constexpr uint64_t METADATA_TYPE_ITUT_T35 = 4;
  // country code US, provider code Dolby, provider oriented code
  constexpr uint8_t dolbyT35[] = {0xB5, 0x00, 0x3B, 0x00, 0x00, 0x08, 0x00};

  size_t pos = 0;
  while (pos < size)
  {
    const uint8_t header = data[pos++];
    if (header & 0x04) // obu_extension_flag
      ++pos;
    uint64_t obuSize = pos < size ? size - pos : 0;
    if ((header & 0x02) && !ReadLeb128(data, size, pos, obuSize)) // obu_has_size_field
      return {};
    if (pos > size || obuSize > size - pos)
      return {};

    const uint8_t* obu = data + pos;
    pos += obuSize;
    if (((header >> 3) & 0x0F) != OBU_METADATA)
      continue;

    size_t offset = 0;
    uint64_t metadataType = 0;
    if (!ReadLeb128(obu, obuSize, offset, metadataType) || metadataType != METADATA_TYPE_ITUT_T35 ||
        obuSize - offset <= sizeof(dolbyT35) ||
        std::memcmp(obu + offset, dolbyT35, sizeof(dolbyT35)) != 0)
      continue;

    std::vector<uint8_t> nal = ParseAv1T35(obu + offset, obuSize - offset);
    if (!nal.empty())
      return nal;
  }
#endif
  return {};
}
} // namespace KODI::UTILS::DOLBYVISION
