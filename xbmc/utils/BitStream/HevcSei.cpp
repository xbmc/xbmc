/*
 *  Copyright (C) 2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HevcSei.h"

#include "utils/BitStream/ItuT35.h"
#include "utils/BitStream/NalUnits.h"
#include "utils/BitStream/SeiMessages.h"

#include <utility>

std::vector<CHevcSei> CHevcSei::ParseSeiRbspInternal(const uint8_t* buf, const size_t len)
{
  using namespace KODI::UTILS::BITSTREAM;

  // nal_type == SEI_PREFIX should already be verified by caller
  std::vector<CHevcSei> messages;
  CSeiMessageReader reader({buf, len}, NalHeaderSize(NalCodec::HEVC));
  SeiMessage message;
  while (reader.Next(message))
  {
    CHevcSei& sei{messages.emplace_back()};
    sei.m_payloadType = message.payloadType;
    sei.m_payloadSize = message.payloadSize;
    sei.m_msgOffset = message.messageOffset;
    sei.m_payloadOffset = message.payloadOffset;
  }
  return messages;
}

std::vector<CHevcSei> CHevcSei::ParseSeiRbsp(const uint8_t* buf, const size_t len)
{
  return ParseSeiRbspInternal(buf, len);
}

std::vector<CHevcSei> CHevcSei::ParseSeiRbspUnclearedEmulation(const uint8_t* inData,
                                                               const size_t inDataLen,
                                                               std::vector<uint8_t>& buf)
{
  using namespace KODI::UTILS::BITSTREAM;

  RemoveEmulationPrevention({inData, inDataLen}, NalHeaderSize(NalCodec::HEVC), buf);
  return ParseSeiRbsp(buf.data(), buf.size());
}

std::optional<const CHevcSei*> CHevcSei::FindHdr10PlusSeiMessage(
    const std::vector<uint8_t>& buf, const std::vector<CHevcSei>& messages)
{
  using namespace KODI::UTILS::BITSTREAM;

  for (const CHevcSei& sei : messages)
  {
    // User Data Registered ITU-T T.35: SMPTE ST 2094-40 of application version 0 or 1
    if (sei.m_payloadType != 4)
      continue;
    const T35Message message{ReadT35({buf.data() + sei.m_payloadOffset, sei.m_payloadSize})};
    if (message.kind == T35Kind::HDR10_PLUS && message.applicationVersion &&
        *message.applicationVersion <= 1)
      return &sei;
  }

  return {};
}

std::pair<bool, std::vector<uint8_t>> CHevcSei::RemoveHdr10PlusFromSeiNalu(const uint8_t* inData,
                                                                           const size_t inDataLen)
{
  bool containsHdr10Plus{false};

  std::vector<uint8_t> buf;
  std::vector<CHevcSei> messages = CHevcSei::ParseSeiRbspUnclearedEmulation(inData, inDataLen, buf);

  if (auto res = CHevcSei::FindHdr10PlusSeiMessage(buf, messages))
  {
    auto msg = *res;

    containsHdr10Plus = true;
    if (messages.size() > 1)
    {
      // Multiple SEI messages in NALU, remove only the HDR10+ one
      buf.erase(std::next(buf.begin(), msg->m_msgOffset),
                std::next(buf.begin(), msg->m_payloadOffset + msg->m_payloadSize));
      std::vector<uint8_t> nal;
      KODI::UTILS::BITSTREAM::AddEmulationPrevention(
          buf, KODI::UTILS::BITSTREAM::NalHeaderSize(KODI::UTILS::BITSTREAM::NalCodec::HEVC), nal);
      buf = std::move(nal);
    }
    else
    {
      // Single SEI message in NALU
      buf.clear();
    }
  }
  else
  {
    // No HDR10+
    buf.clear();
  }

  return {containsHdr10Plus, std::move(buf)};
}
