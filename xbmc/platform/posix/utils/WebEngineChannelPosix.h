/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/IWebEngineTransport.h"
#include "web/WebInputLimits.h"

#include <atomic>
#include <cstddef>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <sys/types.h>

namespace KODI::UTILS::POSIX
{

inline constexpr size_t MAX_ENGINE_FRAME_BYTES =
    8 +
    (sizeof(
         R"({"v":1,"k":"req","id":18446744073709551615,"op":"channel.document","b":{"view":4294967295,"url":"","mimeType":"","cookies":""}})") -
     1) +
    WEB::JSON_BYTES_PER_UTF16_CODE_UNIT * WEB::MAX_URL_BYTES +
    WEB::JSON_BYTES_PER_UTF16_CODE_UNIT * WEB::MAX_MIME_TYPE_BYTES +
    WEB::JSON_BYTES_PER_UTF16_CODE_UNIT * WEB::MAX_COOKIE_HEADER_BYTES;

//! Owns Kodi's end of an engine channel socket and sends and receives framed messages.
class CWebEngineChannelPosix : public WEB::IWebEngineChannel
{
public:
  //! Take ownership of the socket descriptor.
  CWebEngineChannelPosix(int fd, unsigned int run, WEB::IWebEngineChannelObserver& observer);
  ~CWebEngineChannelPosix() override;

  //! Set up the socket and start its I/O thread.
  bool Start() override;
  //! Encode and queue a message; any thread.
  void Send(const WEB::WebChannelMessage& message) override;
  //! Stop and join the I/O thread, then close the descriptors.
  void Close() override;

private:
  void Process();
  void Wake();

  int m_fd{-1};
  const unsigned int m_run;
  int m_wakeRead{-1};
  int m_wakeWrite{-1};
  WEB::IWebEngineChannelObserver& m_observer;
  std::mutex m_mutex;
  std::mutex m_closeMutex;
  std::deque<std::vector<std::byte>> m_outgoing;
  size_t m_offset{0};
  std::atomic<bool> m_stopping{false};
  bool m_started{false};
  std::thread m_thread;
};

} // namespace KODI::UTILS::POSIX
