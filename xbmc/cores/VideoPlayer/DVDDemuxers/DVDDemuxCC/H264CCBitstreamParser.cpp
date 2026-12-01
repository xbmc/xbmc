/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "H264CCBitstreamParser.h"

#include "CaptionBlock.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "utils/BitReader.h"
#include "utils/ItuT35.h"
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
  using namespace KODI::UTILS::BITSTREAM;

  // ITU-T T.35 user data of ATSC A/53: country code 0xB5, provider code 0x0031, "GA94"
  const T35Message message{ReadT35(buf)};
  if (message.kind != T35Kind::ATSC_A53)
  {
    CLog::LogF(LOGDEBUG, "No GA94 user data in SEI payload");
    return;
  }

  // GA94 user data: user_data_type_code 3 (cc_data), flags, em_data, then the cc_data triplets
  const std::span<const uint8_t> userdata{message.payload};

  // Check process_ccData_flag (bit 6 of flags byte)
  if (userdata.size() < 3 || userdata[0] != 3 || !(userdata[1] & 0x40))
  {
    CLog::LogF(LOGDEBUG, "Invalid GA94 flags or payload too small");
    return;
  }

  unsigned ccCount = userdata[1] & 0x1f;
  if (ccCount == 0 || userdata.size() < 3 + ccCount * 3)
  {
    CLog::LogF(LOGDEBUG, "Invalid ccCount ({}) or insufficient data", ccCount);
    return;
  }

  CCaptionBlock& cb = tempBuffer.emplace_back(ccCount * 3);
  std::copy_n(userdata.begin() + 3, ccCount * 3, cb.m_data.begin());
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
  CBitReader bs(buf.subspan(1));

  bs.ReadUE(); // first_mb_in_slice
  if (bs.Error())
  {
    CLog::LogF(LOGDEBUG, "Failed to read first_mb_in_slice");
    return CCPictureType::INVALID;
  }

  int sliceType = bs.ReadUE(); // slice_type
  if (bs.Error())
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
