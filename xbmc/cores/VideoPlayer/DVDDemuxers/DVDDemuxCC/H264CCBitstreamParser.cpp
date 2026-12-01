/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "H264CCBitstreamParser.h"

#include "Bitstream.h"
#include "CaptionBlock.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "utils/log.h"

#include <algorithm>
#include <limits>

void CH264CCBitstreamParser::ParseSEINALUnit(std::span<const uint8_t> buf,
                                             double pts,
                                             std::vector<CCaptionBlock>& tempBuffer)
{
  // SEI payload structure: [payload_type] [payload_size] [payload_data] [repeat...]
  // payload_type and payload_size use 0xFF for values >= 255

  if (buf.empty())
    return;

  // Payload sizes count the bytes of the RBSP, so remove the emulation prevention bytes (a 0x03
  // after two zero bytes) from the unit after its NAL header byte first
  m_rbsp.clear();
  int zeros = 0;
  for (const uint8_t byte : buf.subspan(1))
  {
    if (zeros >= 2 && byte == 0x03)
    {
      zeros = 0;
      continue;
    }
    zeros = byte == 0 ? zeros + 1 : 0;
    m_rbsp.push_back(byte);
  }
  buf = m_rbsp;

  size_t seiPos = 0;

  // A value coded as 0xFF bytes, each adding 255, and a last byte: false where the unit ends first,
  // or where the value would overflow a size_t
  const auto readValue{[&buf, &seiPos](size_t& value)
                       {
                         value = 0;
                         while (seiPos < buf.size())
                         {
                           const uint8_t byte{buf[seiPos++]};
                           if (value > std::numeric_limits<size_t>::max() - byte)
                             return false;
                           value += byte;
                           if (byte != 0xFF)
                             return true;
                         }
                         return false;
                       }};

  while (seiPos < buf.size())
  {
    // Read payload type and size (supports extended values with 0xFF bytes)
    size_t payloadType = 0;
    size_t payloadSize = 0;
    if (!readValue(payloadType) || !readValue(payloadSize))
      break;

    // A payload past the end of the unit ends it
    if (payloadSize > buf.size() - seiPos)
      break;

    // Check if this is user_data_registered_itu_t_t35 (type 4) with GA94 CC data
    if (payloadType == 4)
      ProcessSEIPayload(buf.subspan(seiPos, payloadSize), pts, tempBuffer);

    seiPos += payloadSize;
  }
}

void CH264CCBitstreamParser::ProcessSEIPayload(std::span<const uint8_t> buf,
                                               double pts,
                                               std::vector<CCaptionBlock>& tempBuffer)
{
  if (buf.size() < 8)
  {
    CLog::LogF(LOGDEBUG, "SEI payload too small ({})", buf.size());
    return;
  }

  // SEI user data may have ITU-T T.35 prefix or direct GA94 format
  // ITU-T T.35 format: country_code(1 byte) + provider_code(2 bytes) + user_data
  // Example: B5 00 31 47 41 39 34 03 ... (0xB5=USA, 0x0031=ATSC, "GA94"...)
  //
  // Direct GA94 format: 47 41 39 34 03 ... ("GA94"...)

  int gaOffset = -1;

  // Check for ITU-T T.35 format with GA94 at offset 3
  if (buf.size() >= 11 && buf[3] == 'G' && buf[4] == 'A' && buf[5] == '9' && buf[6] == '4' &&
      buf[7] == 3)
  {
    gaOffset = 3;
  }
  // Check for direct GA94 format at offset 0
  else if (buf.size() >= 8 && buf[0] == 'G' && buf[1] == 'A' && buf[2] == '9' && buf[3] == '4' &&
           buf[4] == 3)
  {
    gaOffset = 0;
  }

  if (gaOffset == -1)
  {
    CLog::LogF(LOGDEBUG, "GA94 marker not found in SEI payload");
    return;
  }

  // GA94 format: 'G' 'A' '9' '4' 0x03 flags ccData...
  std::span<const uint8_t> userdata = buf.subspan(gaOffset);

  // Check process_ccData_flag (bit 6 of flags byte)
  if (userdata.size() < 5 || !(userdata[5] & 0x40))
  {
    CLog::LogF(LOGDEBUG, "Invalid GA94 flags or payload too small");
    return;
  }

  unsigned ccCount = userdata[5] & 0x1f;
  if (ccCount == 0 || userdata.size() < 7 + ccCount * 3)
  {
    CLog::LogF(LOGDEBUG, "Invalid ccCount ({}) or insufficient data", ccCount);
    return;
  }

  CCaptionBlock& cb = tempBuffer.emplace_back(ccCount * 3);
  std::copy_n(userdata.begin() + 7, ccCount * 3, cb.m_data.begin());
  cb.m_pts = pts;
}

CCPictureType CH264CCBitstreamParser::DetectSliceType(std::span<const uint8_t> buf)
{
  if (buf.size() < 2)
  {
    CLog::LogF(LOGDEBUG, "Slice too small ({})", buf.size());
    return CCPictureType::INVALID;
  }

  // Skip NAL header byte - RBSP data starts at buf+1
  CBitstream bs(buf.data() + 1, (buf.size() - 1) * 8);

  bs.readGolombUE(); // first_mb_in_slice
  if (bs.hasError())
  {
    CLog::LogF(LOGDEBUG, "Failed to read first_mb_in_slice");
    return CCPictureType::INVALID;
  }

  int sliceType = bs.readGolombUE(); // slice_type
  if (bs.hasError())
  {
    CLog::LogF(LOGDEBUG, "Failed to read slice_type");
    return CCPictureType::INVALID;
  }

  // H.264 slice types:
  // 0,5 = P (predicted)
  // 1,6 = B (bi-directional)
  // 2,7 = I (intra)
  // 3,8 = SP
  // 4,9 = SI

  if (sliceType == 2 || sliceType == 7) // I slice
    return CCPictureType::I_FRAME;
  else if (sliceType == 0 || sliceType == 5) // P slice
    return CCPictureType::P_FRAME;

  return CCPictureType::OTHER;
}
