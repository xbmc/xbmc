/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebChannelStream.h"

#include "web/WebChannel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

using namespace KODI::WEB;

namespace
{

uint32_t ReadU32(const std::byte* data)
{
  return static_cast<uint32_t>(data[0]) | static_cast<uint32_t>(data[1]) << 8 |
         static_cast<uint32_t>(data[2]) << 16 | static_cast<uint32_t>(data[3]) << 24;
}

void WriteU32(std::vector<std::byte>& data, uint32_t value)
{
  data.push_back(std::byte(value & 0xFF));
  data.push_back(std::byte((value >> 8) & 0xFF));
  data.push_back(std::byte((value >> 16) & 0xFF));
  data.push_back(std::byte((value >> 24) & 0xFF));
}

void Append(std::vector<std::byte>& data, std::string_view bytes)
{
  for (const char byte : bytes)
    data.push_back(std::byte(byte));
}

bool AppendUntilHeld(std::vector<std::byte>& buffer,
                     size_t offset,
                     size_t wanted,
                     std::span<const std::byte> input,
                     size_t& position)
{
  const size_t held = buffer.size() - offset;
  if (held >= wanted)
    return true;
  const size_t count = std::min(wanted - held, input.size() - position);
  buffer.insert(buffer.end(), input.begin() + position, input.begin() + position + count);
  position += count;
  return buffer.size() - offset >= wanted;
}

uint64_t HeaderSize(const std::byte* data)
{
  const uint32_t bodyCount = ReadU32(data + 4);
  return 8 + 4ull * bodyCount;
}

uint64_t DeclaredFrameSize(const std::byte* data, size_t available)
{
  if (available < 8)
    return 0;
  const uint32_t envelopeLength = ReadU32(data);
  const uint32_t bodyCount = ReadU32(data + 4);
  const uint64_t headerSize = HeaderSize(data);
  if (headerSize > available)
    return 0;
  uint64_t size = headerSize;
  if (size > std::numeric_limits<uint64_t>::max() - envelopeLength)
    return 0;
  size += envelopeLength;
  for (uint32_t index = 0; index < bodyCount; ++index)
  {
    const uint32_t length = ReadU32(data + static_cast<size_t>(8 + 4ull * index));
    if (size > std::numeric_limits<uint64_t>::max() - length)
      return 0;
    size += length;
  }
  return size;
}

// The size of the frame at the front of the buffer, 0 while it is incomplete or claims more
// than a 64-bit size
size_t FrameAt(const std::byte* data, size_t available)
{
  const uint64_t size = DeclaredFrameSize(data, available);
  return size != 0 && size <= available ? static_cast<size_t>(size) : 0;
}

} // namespace

CWebChannelStream::CWebChannelStream(size_t maximum) : m_maximum(maximum)
{
}

bool CWebChannelStream::Encode(const WebChannelMessage& message, std::vector<std::byte>& frame)
{
  if (message.envelope.size() > std::numeric_limits<uint32_t>::max() ||
      message.bodies.size() > std::numeric_limits<uint32_t>::max())
  {
    return false;
  }
  uint64_t total = 8 + message.envelope.size();
  for (const auto& body : message.bodies)
  {
    if (total > std::numeric_limits<uint64_t>::max() - body.size())
      return false;
    total += body.size();
  }
  if (total > std::numeric_limits<size_t>::max())
    return false;

  frame.clear();
  frame.reserve(static_cast<size_t>(total));
  WriteU32(frame, static_cast<uint32_t>(message.envelope.size()));
  WriteU32(frame, static_cast<uint32_t>(message.bodies.size()));
  for (const auto& body : message.bodies)
    WriteU32(frame, static_cast<uint32_t>(body.size()));
  Append(frame, message.envelope);
  for (const auto& body : message.bodies)
    Append(frame, body);
  return true;
}

void CWebChannelStream::Feed(std::span<const std::byte> data)
{
  if (m_violation || data.empty())
    return;

  size_t input = 0;
  size_t offset = 0;
  while (input < data.size())
  {
    try
    {
      if (!AppendUntilHeld(m_buffer, offset, 8, data, input))
        return;

      const uint64_t headerSize = HeaderSize(m_buffer.data() + offset);
      if (headerSize > m_maximum)
      {
        m_violation = true;
        return;
      }
      if (!AppendUntilHeld(m_buffer, offset, static_cast<size_t>(headerSize), data, input))
        return;

      const std::byte* header = m_buffer.data() + offset;
      const uint64_t frameSize = DeclaredFrameSize(header, m_buffer.size() - offset);
      if (frameSize == 0 || frameSize > m_maximum)
      {
        m_violation = true;
        return;
      }
      if (!AppendUntilHeld(m_buffer, offset, static_cast<size_t>(frameSize), data, input))
        return;
      offset += static_cast<size_t>(frameSize);
    }
    catch (const std::bad_alloc&)
    {
      m_violation = true;
      return;
    }
  }
}

std::optional<WebChannelMessage> CWebChannelStream::Next()
{
  if (m_violation)
    return std::nullopt;
  const size_t frameSize = FrameAt(m_buffer.data(), m_buffer.size());
  if (frameSize == 0)
    return std::nullopt;

  try
  {
    m_lastFrame.assign(m_buffer.begin(), m_buffer.begin() + frameSize);
    const auto* bytes = m_lastFrame.data();
    const auto* text = reinterpret_cast<const char*>(bytes);
    const uint32_t envelopeLength = ReadU32(bytes);
    const uint32_t bodyCount = ReadU32(bytes + 4);
    const size_t headerSize = 8 + 4ull * bodyCount;

    WebChannelMessage message;
    message.envelope.assign(text + headerSize, text + headerSize + envelopeLength);
    size_t offset = headerSize + envelopeLength;
    for (uint32_t index = 0; index < bodyCount; ++index)
    {
      const uint32_t length = ReadU32(bytes + static_cast<size_t>(8 + 4ull * index));
      message.bodies.emplace_back(text + offset, length);
      offset += length;
    }

    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + frameSize);
    return message;
  }
  catch (const std::bad_alloc&)
  {
    m_violation = true;
    return std::nullopt;
  }
}

void CWebChannelStream::End()
{
  if (m_violation)
    return;
  // the stream ends at a frame boundary where every held byte is a whole frame
  size_t offset = 0;
  while (offset < m_buffer.size())
  {
    const size_t frame = FrameAt(m_buffer.data() + offset, m_buffer.size() - offset);
    if (frame == 0)
    {
      m_violation = true;
      return;
    }
    offset += frame;
  }
}

bool CWebChannelStream::Violation() const
{
  return m_violation;
}

size_t CWebChannelStream::Held() const
{
  return m_buffer.size();
}
