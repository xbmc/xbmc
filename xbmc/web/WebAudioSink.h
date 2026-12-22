/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace KODI::WEB
{

enum class WebAudioEncoding
{
  UNKNOWN,
  U8,
  S16,
  //! 24 bits in 3 bytes
  S24,
  //! 24 bits in the low 3 bytes of 32-bit words
  S24_32,
  S32,
  F32,
  F64,
  AC3,
  EAC3,
  DTS,
};

/*!
 * \brief The audio an audio sink of the engine is about to send; the compressed encodings arrive
 * as IEC 61937 bursts and take their channels from the stream
 */
struct WebAudioFormat
{
  WebAudioEncoding encoding{WebAudioEncoding::UNKNOWN};
  bool bigEndian{false};
  unsigned int sampleRate{0};
  std::vector<AEChannel> channels;
};

/*!
 * \brief How a PCM encoding of web audio reaches the audio engine
 */
struct PcmLayout
{
  AEDataFormat format;
  unsigned int wireBytes;
  unsigned int engineBytes;
  bool bigEndian;
  bool repack;
};

/*!
 * \brief What an audio sink of the engine plays through
 */
class IWebAudioTarget
{
public:
  virtual ~IWebAudioTarget() = default;

  virtual bool SupportsRaw(AEAudioFormat& format) = 0;
  virtual bool Open(AEAudioFormat& format) = 0;
  virtual void Close() = 0;
  virtual bool IsOpen() const = 0;

  /*!
   * \brief Play frames of the open format; returns how many were taken
   */
  virtual unsigned int AddData(const uint8_t* data, unsigned int frames) = 0;
  virtual void Pause() = 0;
  virtual void Resume() = 0;
  virtual void Flush() = 0;
  virtual double GetDelay() = 0;
};

/*!
 * \brief Plays through a stream of Kodi's audio engine
 */
class CWebAudioEngineTarget : public IWebAudioTarget
{
public:
  ~CWebAudioEngineTarget() override;

  // implementation of IWebAudioTarget
  bool SupportsRaw(AEAudioFormat& format) override;
  bool Open(AEAudioFormat& format) override;
  void Close() override;
  bool IsOpen() const override { return m_stream != nullptr; }
  unsigned int AddData(const uint8_t* data, unsigned int frames) override;
  void Pause() override;
  void Resume() override;
  void Flush() override;
  double GetDelay() override;

private:
  IAE::StreamPtr m_stream;
};

class IWebAudioSinkObserver
{
public:
  virtual ~IWebAudioSinkObserver() = default;

  /*!
   * \brief The sink has handed more of its audio to the target
   */
  virtual void OnWebAudioConsumed() = 0;
};

/*!
 * \brief One audio sink of the engine: takes the audio in the encoding the engine sends and plays
 * it through its target. Audio of a format the target takes no stream of for now, such as PCM
 * beside a passthrough stream of Kodi's, is consumed silently at its own rate, as a device would
 * play it, so that the sink's clock keeps time; the target is asked again each time that audio
 * has played. Not thread safe.
 */
class CWebAudioSink
{
public:
  //! Nanoseconds on CLOCK_MONOTONIC, the clock of the stamps of kodi-web-audio
  using Clock = std::function<int64_t()>;

  CWebAudioSink(std::unique_ptr<IWebAudioTarget> target,
                IWebAudioSinkObserver& observer,
                Clock clock);
  ~CWebAudioSink();

  /*!
   * \brief Whether the target takes the samples of a PCM encoding as sent
   */
  static bool IsDirect(WebAudioEncoding encoding, bool bigEndian);

  bool SupportsPassthrough(WebAudioEncoding encoding, unsigned int sampleRate);

  /*!
   * \brief Drop the audio taken so far and play format from now on; false when Kodi never plays
   * it, which leaves the sink without a format
   */
  bool SetFormat(const WebAudioFormat& format);

  /*!
   * \brief Take audio of the format set; dropped while the sink has none
   */
  void Write(const uint8_t* data, size_t size);

  /*!
   * \brief Hand audio written so far to the target; true while more of it waits for the target
   */
  bool Feed();
  void Flush();
  void SetPaused(bool paused);
  void Close();

  bool IsFeedable() const { return m_feedable; }
  bool IsPaused() const { return m_paused; }
  bool IsPlaying() const { return (m_target->IsOpen() || m_silent) && !m_paused; }

  /*!
   * \brief The bytes, as written, handed to the target or consumed silently since the last format
   * or flush
   */
  uint64_t GetConsumed() const { return m_consumed; }

  /*!
   * \brief Seconds until the audio consumed so far is heard, or would have been
   */
  double GetDelay() const;

  /*!
   * \brief When the audio consumed silently has played and Feed() takes what waits; none while
   * nothing waits for that
   */
  std::optional<int64_t> GetDeadline() const;

private:
  struct Packet
  {
    std::vector<uint8_t> data;
    CAEStreamInfo info;
    unsigned int sampleRate;
    unsigned int channels;
    uint64_t bytes;
  };

  bool FeedPcm();
  bool FeedRaw();
  bool Unpack();
  void CountPadding();
  bool AddPacket(const Packet& packet);
  bool OpenTarget();
  void BeSilent();
  bool IsSilentlyPlaying() const;
  int64_t SilentEnd() const;
  void PlaySilently(uint64_t units, uint64_t rate);

  const std::unique_ptr<IWebAudioTarget> m_target;
  IWebAudioSinkObserver& m_observer;
  const Clock m_clock;

  AEAudioFormat m_format;
  WebAudioEncoding m_encoding{WebAudioEncoding::UNKNOWN};
  PcmLayout m_pcm{};
  unsigned int m_frameBytes{0};
  unsigned int m_wireFrameBytes{0};
  bool m_paused{false};
  bool m_feedable{false};
  uint64_t m_consumed{0};

  //! The target takes no stream of the format for now, so the audio is consumed silently: units
  //! (frames of PCM, bytes of bursts) at a rate per second since a start, as a device plays them
  bool m_silent{false};
  int64_t m_silentStart{0};
  uint64_t m_silentUnits{0};
  uint64_t m_silentRate{0};
  //! What was left to play when the sink paused
  int64_t m_silentLeft{0};
  //! When audio was written last; nothing is written while whole units wait to be fed
  int64_t m_arrival{0};

  std::vector<uint8_t> m_pending;
  size_t m_pendingOffset{0};

  CAEStreamParser m_parser;
  std::vector<uint8_t> m_frame;
  uint8_t* m_parsed{nullptr};
  unsigned int m_parsedCapacity{0};
  uint64_t m_unaccounted{0};
  std::deque<Packet> m_packets;
};

} // namespace KODI::WEB
