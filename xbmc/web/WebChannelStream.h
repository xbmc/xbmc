/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace KODI::WEB
{

struct WebChannelMessage;

/*!
 * \brief The byte-stream framing of a CWebChannel: one frame per message, all integers
 * unsigned 32-bit little endian: the envelope's length, the number of bodies, one length per
 * body in index order, the envelope, and the bodies in index order.
 */
class CWebChannelStream
{
public:
  //! The maximum size of one frame
  explicit CWebChannelStream(size_t maximum = std::numeric_limits<size_t>::max());

  //! The frame that carries the message; false where a length would exceed 32 bits
  static bool Encode(const WebChannelMessage& message, std::vector<std::byte>& frame);

  //! Feed bytes of the stream as they arrive; a frame may be split at any byte
  void Feed(std::span<const std::byte> data);

  //! The next complete frame, in the order the frames arrive; the message is valid until the
  //! next call to the stream
  std::optional<WebChannelMessage> Next();

  //! End the stream; a frame still incomplete is a violation
  void End();

  //! True where the bytes of a frame cannot be held or the stream ended inside a frame
  bool Violation() const;

  //! The bytes still held for frames not given back
  size_t Held() const;

private:
  size_t m_maximum;
  std::vector<std::byte> m_buffer;
  std::vector<std::byte> m_lastFrame;
  bool m_violation{false};
};

} // namespace KODI::WEB
