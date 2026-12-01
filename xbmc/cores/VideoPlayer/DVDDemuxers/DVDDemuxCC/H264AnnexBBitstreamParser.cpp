/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "H264AnnexBBitstreamParser.h"

#include "CaptionBlock.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <ranges>
#include <span>

CCPictureType CH264AnnexBBitstreamParser::ParsePacket(DemuxPacket* pPacket,
                                                      std::vector<CCaptionBlock>& tempBuffer,
                                                      std::vector<CCaptionBlock>& reorderBuffer)
{
  CCPictureType picType = CCPictureType::OTHER;
  uint32_t startcode = 0xffffffff;
  int p = 0;
  int len;

  // Scan packet for Annex B start codes (0x000001 or 0x00000001)
  while ((len = pPacket->iSize - p) > 3)
  {
    // Check for start code in the form 0x000001xx
    if ((startcode & 0xffffff00) == 0x00000100)
    {
      // Extract NAL unit type (lower 5 bits) while masking out nal_ref_idc (bits 6-5)
      // Mask 0x9F = 0b10011111 keeps forbidden_zero_bit (bit 7) and nal_unit_type (bits 4-0)
      int scode = startcode & 0x9F;

      // Slice NAL units (types 1-5) - determine picture type
      if (scode >= 1 && scode <= 5)
      {
        // Start at the NAL header, the last byte of startcode, as DetectSliceType expects
        std::span<const uint8_t> buf(pPacket->pData + p - 1, len + 1);

        if (len > 1)
        {
          CCPictureType slicePicType = DetectSliceType(buf);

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
      // SEI NAL unit (type 6) - extract closed caption data
      else if (scode == 0x06)
      {
        // The unit runs from its header, the last byte of startcode, to the next start code
        constexpr std::array<uint8_t, 3> START_CODE{0x00, 0x00, 0x01};
        const uint8_t* const unit = pPacket->pData + p - 1;
        const uint8_t* const unitEnd =
            std::search(pPacket->pData + p, pPacket->pData + pPacket->iSize, START_CODE.begin(),
                        START_CODE.end());
        ParseSEINALUnit(std::span(unit, unitEnd), pPacket->pts, tempBuffer);
      }
    }

    startcode = startcode << 8 | pPacket->pData[p++];
  }

  return picType;
}
