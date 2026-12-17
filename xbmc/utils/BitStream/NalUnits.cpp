/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NalUnits.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace KODI::UTILS::BITSTREAM
{
bool IsIrap(NalCodec codec, uint8_t type)
{
  if (codec == NalCodec::H264)
    return type == 5; // IDR picture
  return type >= 16 && type <= 23; // BLA_W_LP to RSV_IRAP_VCL23
}

CNalUnitReader::CNalUnitReader(NalCodec codec,
                               std::span<const uint8_t> data,
                               unsigned int lengthSize)
  : m_codec(codec),
    m_data(data),
    m_lengthSize(lengthSize)
{
}

bool CNalUnitReader::Next(NalUnit& unit)
{
  if (m_error || m_position >= m_data.size())
    return false;

  size_t start{0};
  size_t end{0};
  if (m_lengthSize > 0)
  {
    if (m_data.size() - m_position < m_lengthSize)
    {
      m_error = true;
      return false;
    }
    size_t size{0};
    for (unsigned int i = 0; i < m_lengthSize; ++i)
      size = (size << 8) | m_data[m_position + i];
    start = m_position + m_lengthSize;
    if (size > m_data.size() - start)
    {
      m_error = true;
      return false;
    }
    unit.offset = m_position;
    end = start + size;
  }
  else
  {
    // A start code with at least a byte after it, as FindStartCode() finds one
    const uint8_t* const begin{m_data.data()};
    const uint8_t* const dataEnd{begin + m_data.size()};
    const uint8_t* const startCode{FindStartCode(begin + m_position, dataEnd)};
    if (startCode == dataEnd)
    {
      m_error = !m_started;
      return false;
    }
    unit.offset = static_cast<size_t>(startCode - begin);
    start = unit.offset + 3;

    // The unit runs up to the next start code, which may also be the data's last three bytes
    const uint8_t* next{FindStartCode(begin + start, dataEnd)};
    if (next == dataEnd && dataEnd - (begin + start) >= 3 && dataEnd[-3] == 0 && dataEnd[-2] == 0 &&
        dataEnd[-1] == 1)
      next = dataEnd - 3;
    end = static_cast<size_t>(next - begin);
  }

  m_started = true;
  m_position = end;

  unit.data = m_data.subspan(start, end - start);
  unit.type = 0;
  unit.forbiddenBit = false;
  unit.layerId = 0;
  unit.temporalIdPlus1 = 0;
  if (!unit.data.empty())
  {
    const uint8_t first{unit.data[0]};
    unit.forbiddenBit = (first & 0x80) != 0;
    if (m_codec == NalCodec::H264)
      unit.type = first & 0x1F;
    else
    {
      unit.type = (first >> 1) & 0x3F;
      if (unit.data.size() >= 2)
      {
        unit.layerId = static_cast<uint8_t>(((first & 0x01) << 5) | (unit.data[1] >> 3));
        unit.temporalIdPlus1 = unit.data[1] & 0x07;
      }
    }
  }
  return true;
}

std::span<const uint8_t> WithoutTrailingZeros(std::span<const uint8_t> data)
{
  while (!data.empty() && data.back() == 0)
    data = data.first(data.size() - 1);
  return data;
}

// FFmpeg's nal_find_startcode_internal() (libavformat/nal.c), with its pointers kept within the
// data and its words read with memcpy()
const uint8_t* FindStartCode(const uint8_t* p, const uint8_t* end)
{
  // A word at a time, while the word and the two bytes and the byte after them are left
  for (; end - p >= 7; p += 4)
  {
    uint32_t x;
    std::memcpy(&x, p, sizeof(x));
    if ((x - 0x01010101) & (~x) & 0x80808080) // a zero byte
    {
      if (p[1] == 0)
      {
        if (p[0] == 0 && p[2] == 1)
          return p;
        if (p[2] == 0 && p[3] == 1)
          return p + 1;
      }
      if (p[3] == 0)
      {
        if (p[2] == 0 && p[4] == 1)
          return p + 2;
        if (p[4] == 0 && p[5] == 1)
          return p + 3;
      }
    }
  }

  // A byte at a time, while a start code and a byte after it are left
  for (; end - p >= 4; ++p)
  {
    if (p[0] == 0 && p[1] == 0 && p[2] == 1)
      return p;
  }

  return end;
}

std::optional<unsigned int> AvcCLengthSize(std::span<const uint8_t> avcC)
{
  if (avcC.size() < 5)
    return {};
  return (avcC[4] & 0x03) + 1;
}

std::optional<unsigned int> HvcCLengthSize(std::span<const uint8_t> hvcC)
{
  if (hvcC.size() < 22)
    return {};
  return (hvcC[21] & 0x03) + 1;
}

void RemoveEmulationPrevention(std::span<const uint8_t> nal,
                               size_t headerSize,
                               std::vector<uint8_t>& rbsp)
{
  rbsp.clear();
  rbsp.reserve(nal.size());
  const size_t header{std::min(headerSize, nal.size())};
  rbsp.insert(rbsp.end(), nal.begin(), nal.begin() + header);

  unsigned int zeros{0};
  for (const uint8_t byte : nal.subspan(header))
  {
    if (zeros >= 2 && byte == 0x03)
    {
      zeros = 0;
      continue;
    }
    zeros = byte == 0 ? zeros + 1 : 0;
    rbsp.push_back(byte);
  }
}

void AddEmulationPrevention(std::vector<uint8_t>& nal, size_t headerSize)
{
  const size_t header{std::min(headerSize, nal.size())};
  size_t preventionBytes{0};
  unsigned int zeros{0};
  for (size_t i = header; i < nal.size(); ++i)
  {
    const uint8_t byte{nal[i]};
    if (zeros >= 2 && byte <= 0x03)
    {
      ++preventionBytes;
      zeros = 0;
    }
    zeros = byte == 0 ? zeros + 1 : 0;
  }
  if (preventionBytes == 0)
    return;

  nal.insert(nal.begin() + static_cast<std::ptrdiff_t>(header), preventionBytes, 0);
  size_t write{header};
  zeros = 0;
  for (size_t read = header + preventionBytes; read < nal.size(); ++read)
  {
    const uint8_t byte{nal[read]};
    if (zeros >= 2 && byte <= 0x03)
    {
      nal[write++] = 0x03;
      zeros = 0;
    }
    zeros = byte == 0 ? zeros + 1 : 0;
    nal[write++] = byte;
  }
}
} // namespace KODI::UTILS::BITSTREAM
