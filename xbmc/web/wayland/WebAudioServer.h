/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/Thread.h"
#include "web/WebAudioSink.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct kodi_web_audio_format;
struct kodi_web_audio_shared;

namespace KODI::WEB
{

/*!
 * \brief The connection of one audio sink of the engine, played as a stream of Kodi's audio
 * engine. Runs a thread of its own for the connection.
 */
class CWebAudioStream : private CThread, private IWebAudioSinkObserver
{
public:
  explicit CWebAudioStream(int fd);
  ~CWebAudioStream() override;

  void Start();
  void Stop();
  bool IsDone() const { return m_done; }

private:
  void Process() override;
  bool Handshake();
  bool ReceiveMessage();
  bool HandleFormat(const kodi_web_audio_format& format);
  void HandleData(uint32_t generation, std::span<const uint8_t> data);
  void ApplyControl();
  void Publish();
  void SetTimer(const std::optional<int64_t>& deadline);

  // implementation of IWebAudioSinkObserver
  void OnWebAudioConsumed() override;

  int m_fd;
  int m_eventFd{-1};
  int m_stopFd{-1};
  //! Wakes the connection once the audio the sink consumed silently has played
  int m_timerFd{-1};
  kodi_web_audio_shared* m_shared{nullptr};
  std::atomic<bool> m_done{false};
  std::vector<uint8_t> m_message;
  uint32_t m_generation{0};
  CWebAudioSink m_sink;
};

/*!
 * \brief Serves the kodi-web-audio socket the engine's audio sinks connect to, so that the audio
 * of pages plays through Kodi's audio engine
 */
class CWebAudioServer : private CThread
{
public:
  CWebAudioServer();
  ~CWebAudioServer() override;

  bool Start(const std::string& path);
  void Stop();
  const std::string& GetPath() const { return m_path; }

private:
  void Process() override;
  void Accept();

  std::string m_path;
  int m_listenFd{-1};
  int m_stopFd{-1};
  std::vector<std::unique_ptr<CWebAudioStream>> m_streams;
};

} // namespace KODI::WEB
