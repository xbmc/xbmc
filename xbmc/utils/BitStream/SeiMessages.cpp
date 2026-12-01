/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SeiMessages.h"

#include <cstdint>
#include <limits>
#include <optional>

namespace KODI::UTILS::BITSTREAM
{
std::vector<SeiMessage> ReadSeiMessages(std::span<const uint8_t> rbsp, size_t headerSize)
{
  std::vector<SeiMessage> messages;
  if (rbsp.size() <= headerSize + 2)
    return messages;

  size_t position{headerSize};
  // A value coded as 0xFF bytes, each adding 255, and a last byte. Nothing where the unit ends
  // first, or where the value would overflow a size_t.
  const auto readValue{[rbsp, &position]() -> std::optional<size_t>
                       {
                         size_t value{0};
                         while (position < rbsp.size())
                         {
                           const uint8_t byte{rbsp[position++]};
                           if (value > std::numeric_limits<size_t>::max() - byte)
                             return {};
                           value += byte;
                           if (byte != 0xFF)
                             return value;
                         }
                         return {};
                       }};

  while (true)
  {
    SeiMessage message;
    message.messageOffset = position;
    const std::optional<size_t> payloadType{readValue()};
    if (!payloadType)
      break;
    const std::optional<size_t> payloadSize{readValue()};
    if (!payloadSize || *payloadSize > rbsp.size() - position)
      break;

    message.payloadType = *payloadType;
    message.payloadSize = *payloadSize;
    message.payloadOffset = position;
    position += message.payloadSize;
    messages.emplace_back(message);

    if (rbsp.size() - position <= 1)
      break;
  }
  return messages;
}
} // namespace KODI::UTILS::BITSTREAM
