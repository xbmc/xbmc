/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ICCBitstreamParser.h"

#include <span>

/*!
 * \brief H.264 closed caption bitstream parser
 *
 * Parses H.264 SEI (Supplemental Enhancement Information) payloads containing
 * CEA-608/708 closed caption data, from NAL units framed by start codes (Annex B, as
 * in MPEG-TS) or by sizes (AVCC, as in MP4/MKV).
 *
 * H.264 CC data is embedded in SEI NAL units (type 6) with payload type 4
 * (user_data_registered_itu_t_t35), after the ITU-T T.35 country and provider
 * codes of ATSC and the GA94 identifier.
 */
class CH264CCBitstreamParser : public ICCBitstreamParser
{
public:
  /*!
   * \param lengthSize The size of the NAL unit sizes, lengthSizeMinusOne + 1 of the avcC
   * record, or 0 for start codes
   */
  explicit CH264CCBitstreamParser(unsigned int lengthSize) : m_lengthSize(lengthSize) {}
  ~CH264CCBitstreamParser() override = default;

  /*!
   * \brief Parse packet for closed caption data
   *
   * Extracts CC data from SEI NAL units, and detects picture type from slice headers.
   *
   * \param pPacket H.264 video packet
   * \param tempBuffer Temporary buffer for CC data from reference frames
   * \param reorderBuffer Reorder buffer for CC data
   * \return Picture type (I_FRAME, P_FRAME, OTHER, or INVALID)
   */
  CCPictureType ParsePacket(DemuxPacket* pPacket,
                            std::vector<CCaptionBlock>& tempBuffer,
                            std::vector<CCaptionBlock>& reorderBuffer) override;

  const char* GetName() const override { return "H264CCBitstreamParser"; }

private:
  /*!
   * \brief Process SEI payload containing closed caption data
   *
   * Reads ATSC A/53 closed captions from SEI user data registered by ITU-T T.35:
   * country_code(1) + provider_code(2) + 'GA94'...
   *
   * \param buf The SEI payload, from its country code on
   * \param pts Presentation timestamp for CC data
   * \param tempBuffer Temporary buffer for CC data (for reordering)
   */
  void ProcessSEIPayload(std::span<const uint8_t> buf,
                         double pts,
                         std::vector<CCaptionBlock>& tempBuffer);

  /*!
   * \brief Parse SEI NAL unit for closed caption data
   *
   * Looks for payload type 4 (user_data_registered_itu_t_t35) containing GA94 CC data.
   *
   * \param buf The SEI NAL unit, from its header to its end
   * \param pts Presentation timestamp
   * \param tempBuffer Temporary buffer for CC data
   */
  void ParseSEINALUnit(std::span<const uint8_t> buf,
                       double pts,
                       std::vector<CCaptionBlock>& tempBuffer);

  /*!
   * \brief Detect slice type from H.264 slice header
   *
   * Parses the slice header to determine if this is an I-slice, P-slice, or B-slice.
   * Used to determine when to decode CC data (I/P frames only).
   *
   * \param buf The slice NAL unit, from its header
   * \return Picture type (I_FRAME, P_FRAME, OTHER, or INVALID if parsing fails)
   */
  CCPictureType DetectSliceType(std::span<const uint8_t> buf);

  unsigned int m_lengthSize;
  // The SEI unit being walked, without its emulation prevention bytes
  std::vector<uint8_t> m_rbsp;
};
