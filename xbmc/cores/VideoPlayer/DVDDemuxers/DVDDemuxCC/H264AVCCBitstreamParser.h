/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "H264CCBitstreamParser.h"

#include <span>

/*!
 * \brief H.264 AVCC format closed caption parser
 *
 * Parses H.264 streams in AVCC (AVC1) format used by MP4/MKV containers.
 * AVCC uses length-prefixed NAL units:
 * - big-endian length prefix of 1 to 4 bytes, the size the avcC record gives
 * - NAL unit data (length bytes)
 * - Repeat for each NAL unit
 *
 * Extracts CC data from SEI NAL units (type 6) with payload type 4.
 */
class CH264AVCCBitstreamParser : public CH264CCBitstreamParser
{
public:
  /*!
   * \param lengthSize The size of the NAL unit lengths, lengthSizeMinusOne + 1 of the avcC record
   */
  explicit CH264AVCCBitstreamParser(int lengthSize = 4) : m_lengthSize(lengthSize) {}
  ~CH264AVCCBitstreamParser() override = default;

  /*!
   * \brief Parse AVCC packet for closed caption data
   *
   * Iterates through length-prefixed NAL units, extracting CC data from
   * SEI payloads and detecting picture type from slice headers.
   *
   * \param pPacket H.264 video packet in AVCC format
   * \param tempBuffer Temporary buffer for CC data from reference frames
   * \param reorderBuffer Reorder buffer for CC data
   * \return Picture type (I_FRAME, P_FRAME, or OTHER)
   */
  CCPictureType ParsePacket(DemuxPacket* pPacket,
                            std::vector<CCaptionBlock>& tempBuffer,
                            std::vector<CCaptionBlock>& reorderBuffer) override;

  const char* GetName() const override { return "H264AVCCBitstreamParser"; }

private:
  int m_lengthSize;
};
