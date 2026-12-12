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
CSeiMessageReader::CSeiMessageReader(std::span<const uint8_t> rbsp, size_t headerSize)
  : m_rbsp(rbsp),
    m_position(headerSize),
    m_done(rbsp.size() <= headerSize + 2)
{
}

bool CSeiMessageReader::Next(SeiMessage& message)
{
  if (m_done)
    return false;

  const size_t messageOffset{m_position};
  const std::optional<size_t> payloadType{ReadValue()};
  const std::optional<size_t> payloadSize{payloadType ? ReadValue() : std::nullopt};
  if (!payloadSize || *payloadSize > m_rbsp.size() - m_position)
  {
    m_done = true;
    return false;
  }

  message.payloadType = *payloadType;
  message.payloadSize = *payloadSize;
  message.messageOffset = messageOffset;
  message.payloadOffset = m_position;
  m_position += message.payloadSize;
  // A byte or less left is the trailing bits
  m_done = m_rbsp.size() - m_position <= 1;
  return true;
}

std::optional<size_t> CSeiMessageReader::ReadValue()
{
  size_t value{0};
  while (m_position < m_rbsp.size())
  {
    const uint8_t byte{m_rbsp[m_position++]};
    if (value > std::numeric_limits<size_t>::max() - byte)
      return {};
    value += byte;
    if (byte != 0xFF)
      return value;
  }
  return {};
}
} // namespace KODI::UTILS::BITSTREAM
