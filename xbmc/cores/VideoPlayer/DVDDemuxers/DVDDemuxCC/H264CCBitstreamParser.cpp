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
#include "utils/BitStream/BitReader.h"
#include "utils/BitStream/ItuT35.h"
#include "utils/BitStream/NalUnits.h"
#include "utils/BitStream/SeiMessages.h"
#include "utils/log.h"

#include <algorithm>
#include <iterator>
#include <ranges>

using namespace KODI::UTILS::BITSTREAM;

CCPictureType CH264CCBitstreamParser::ParsePacket(DemuxPacket* pPacket,
                                                  std::vector<CCaptionBlock>& tempBuffer,
                                                  std::vector<CCaptionBlock>& reorderBuffer)
{
  CCPictureType picType = CCPictureType::OTHER;
  if (!pPacket->pData || pPacket->iSize <= 0)
    return picType;

  CNalUnitReader reader(NalCodec::H264, {pPacket->pData, static_cast<size_t>(pPacket->iSize)},
                        m_lengthSize);
  NalUnit unit;
  while (reader.Next(unit))
  {
    if (unit.data.empty())
    {
      // A size of 0 ends a length-prefixed packet
      if (m_lengthSize > 0)
      {
        CLog::LogF(LOGDEBUG, "NAL size 0 at position {}, packet size {}", unit.offset,
                   pPacket->iSize);
        break;
      }
      continue;
    }

    // FFmpeg's decoder skips a unit with the forbidden bit set
    if (unit.forbiddenBit)
      continue;

    // Process slice NAL units (types 1-5) to determine picture type
    if (unit.type >= 1 && unit.type <= 5)
    {
      if (unit.data.size() > 1) // Need at least NAL header + RBSP data
      {
        CCPictureType slicePicType = DetectSliceType(unit.data);

        // If parsing failed due to corrupted Golomb codes, mark entire packet as invalid
        if (slicePicType == CCPictureType::INVALID)
        {
          CLog::LogF(LOGDEBUG, "Corrupted slice header detected, marking packet as invalid");
          // Flush any CC data from tempBuffer to reorderBuffer before returning
          std::ranges::move(std::views::reverse(tempBuffer), std::back_inserter(reorderBuffer));
          return CCPictureType::INVALID;
        }

        // Update picture type (prefer I-frame > P-frame > OTHER)
        if (slicePicType == CCPictureType::I_FRAME)
          picType = CCPictureType::I_FRAME;
        else if (slicePicType == CCPictureType::P_FRAME && picType == CCPictureType::OTHER)
          picType = CCPictureType::P_FRAME;

        // If this is a B-frame, move CC data from temp to reorder buffer
        if (picType == CCPictureType::OTHER)
        {
          std::ranges::move(std::views::reverse(tempBuffer), std::back_inserter(reorderBuffer));
        }
      }
    }
    // Process SEI NAL unit (type 6) for closed caption data
    else if (unit.type == 6)
      ParseSEINALUnit(unit.data, pPacket->pts, tempBuffer);
  }

  if (reader.Error() && m_lengthSize > 0)
    CLog::LogF(LOGDEBUG, "Invalid NAL size at position {}, packet size {}", reader.Position(),
               pPacket->iSize);

  return picType;
}

void CH264CCBitstreamParser::ParseSEINALUnit(std::span<const uint8_t> buf,
                                             double pts,
                                             std::vector<CCaptionBlock>& tempBuffer)
{
  // Payload sizes count the bytes of the RBSP, so remove the emulation prevention bytes first
  RemoveEmulationPrevention(buf, NalHeaderSize(NalCodec::H264), m_rbsp);

  for (const SeiMessage& message : ReadSeiMessages(m_rbsp, NalHeaderSize(NalCodec::H264)))
  {
    // Check if this is user_data_registered_itu_t_t35 (type 4) with GA94 CC data
    if (message.payloadType == 4)
      ProcessSEIPayload(std::span(m_rbsp).subspan(message.payloadOffset, message.payloadSize), pts,
                        tempBuffer);
  }
}

void CH264CCBitstreamParser::ProcessSEIPayload(std::span<const uint8_t> buf,
                                               double pts,
                                               std::vector<CCaptionBlock>& tempBuffer)
{
  // ITU-T T.35 user data of ATSC A/53: country code 0xB5, provider code 0x0031, "GA94"
  const T35Message message{ReadT35(buf)};
  if (message.kind != T35Kind::ATSC_A53)
    return;

  // GA94 user data: user_data_type_code 3 (cc_data), flags, em_data, then the cc_data triplets
  const std::span<const uint8_t> userdata{message.payload};
  if (userdata.empty() || userdata[0] != 3)
    return;

  // Check process_ccData_flag (bit 6 of flags byte)
  if (userdata.size() < 3 || !(userdata[1] & 0x40))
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
