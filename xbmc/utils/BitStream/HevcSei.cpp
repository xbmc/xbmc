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

void CHevcSei::ParseSeiRbspInternal(const uint8_t* buf, size_t len, std::vector<CHevcSei>& messages)
{
  using namespace KODI::UTILS::BITSTREAM;

  // nal_type == SEI_PREFIX should already be verified by caller
  messages.clear();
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
}

std::vector<CHevcSei> CHevcSei::ParseSeiRbsp(const uint8_t* buf, const size_t len)
{
  std::vector<CHevcSei> messages;
  ParseSeiRbspInternal(buf, len, messages);
  return messages;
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
  std::vector<uint8_t> buf;
  std::vector<CHevcSei> messages;
  const bool containsHdr10Plus = RemoveHdr10PlusFromSeiNalu(inData, inDataLen, buf, messages);
  return {containsHdr10Plus, std::move(buf)};
}

bool CHevcSei::RemoveHdr10PlusFromSeiNalu(const uint8_t* inData,
                                          size_t inDataLen,
                                          std::vector<uint8_t>& buf,
                                          std::vector<CHevcSei>& messages)
{
  using namespace KODI::UTILS::BITSTREAM;

  RemoveEmulationPrevention({inData, inDataLen}, NalHeaderSize(NalCodec::HEVC), buf);
  ParseSeiRbspInternal(buf.data(), buf.size(), messages);

  if (auto res = CHevcSei::FindHdr10PlusSeiMessage(buf, messages))
  {
    auto msg = *res;

    if (messages.size() > 1)
    {
      // Multiple SEI messages in NALU, remove only the HDR10+ one
      buf.erase(std::next(buf.begin(), msg->m_msgOffset),
                std::next(buf.begin(), msg->m_payloadOffset + msg->m_payloadSize));
      AddEmulationPrevention(buf, NalHeaderSize(NalCodec::HEVC));
    }
    else
    {
      // Single SEI message in NALU
      buf.clear();
    }
    return true;
  }

  // No HDR10+
  buf.clear();
  return false;
}
