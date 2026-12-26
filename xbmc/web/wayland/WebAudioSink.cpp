/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebAudioSink.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEPackIEC61937.h"
#include "utils/log.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

using namespace KODI::WEB;

namespace
{

constexpr int64_t NS_PER_SECOND = 1000000000;

// bursts of a stream fill the IEC 60958 frames at the rate Kodi passes the stream through at
uint64_t BurstBytesPerSecond(const CAEStreamInfo& info)
{
  return OUT_FRAMESTOBYTES(static_cast<uint64_t>(CAEBitstreamPacker::GetOutputRate(info)));
}

bool IsNativeOrder(bool bigEndian)
{
  return bigEndian == (std::endian::native == std::endian::big);
}

// the engine takes PCM in its native byte order and 24 bits at the top of 32-bit words only,
// the other layouts are repacked sample by sample on the way in
bool GetPcmLayout(WebAudioEncoding encoding, bool bigEndian, PcmLayout& layout)
{
  switch (encoding)
  {
    case WebAudioEncoding::U8:
      layout = {AE_FMT_U8, 1, 1, false, false};
      return true;
    case WebAudioEncoding::S16:
      layout = {AE_FMT_S16NE, 2, 2, bigEndian, false};
      return true;
    case WebAudioEncoding::S24:
      layout = {AE_FMT_S24NE4MSB, 3, 4, bigEndian, true};
      return true;
    case WebAudioEncoding::S24_32:
      layout = {AE_FMT_S24NE4MSB, 4, 4, bigEndian, true};
      return true;
    case WebAudioEncoding::S32:
      layout = {AE_FMT_S32NE, 4, 4, bigEndian, false};
      return true;
    case WebAudioEncoding::F32:
      layout = {AE_FMT_FLOAT, 4, 4, bigEndian, false};
      return true;
    case WebAudioEncoding::F64:
      layout = {AE_FMT_DOUBLE, 8, 8, bigEndian, false};
      return true;
    default:
      return false;
  }
}

bool IsPcm(WebAudioEncoding encoding)
{
  PcmLayout layout;
  return GetPcmLayout(encoding, false, layout);
}

bool IsEngineLayout(const PcmLayout& layout)
{
  return !layout.repack && (layout.wireBytes == 1 || IsNativeOrder(layout.bigEndian));
}

int32_t Read24(const uint8_t* sample, const PcmLayout& layout)
{
  // the significant bytes of a 4-byte S24_32 word are its low three
  const uint8_t* bytes = layout.bigEndian ? sample + layout.wireBytes - 3 : sample;
  const uint32_t value = layout.bigEndian ? (bytes[0] << 16) | (bytes[1] << 8) | bytes[2]
                                          : bytes[0] | (bytes[1] << 8) | (bytes[2] << 16);
  return static_cast<int32_t>(value << 8);
}

void AppendPcm(const PcmLayout& layout, const uint8_t* data, size_t size, std::vector<uint8_t>& out)
{
  const size_t samples = size / layout.wireBytes;
  const size_t start = out.size();

  if (IsEngineLayout(layout))
  {
    out.insert(out.end(), data, data + samples * layout.wireBytes);
    return;
  }

  out.resize(start + samples * layout.engineBytes);
  uint8_t* dst = out.data() + start;
  for (size_t i = 0; i < samples; ++i, data += layout.wireBytes, dst += layout.engineBytes)
  {
    if (layout.repack)
    {
      const int32_t value = Read24(data, layout);
      memcpy(dst, &value, sizeof(value));
    }
    else
    {
      std::reverse_copy(data, data + layout.wireBytes, dst);
    }
  }
}

CAEStreamInfo::DataType RawType(WebAudioEncoding encoding)
{
  switch (encoding)
  {
    case WebAudioEncoding::AC3:
      return CAEStreamInfo::STREAM_TYPE_AC3;
    case WebAudioEncoding::EAC3:
      return CAEStreamInfo::STREAM_TYPE_EAC3;
    case WebAudioEncoding::DTS:
      return CAEStreamInfo::STREAM_TYPE_DTS_512;
    default:
      return CAEStreamInfo::STREAM_TYPE_NULL;
  }
}

} // unnamed namespace

CWebAudioEngineTarget::~CWebAudioEngineTarget()
{
  Close();
}

bool CWebAudioEngineTarget::SupportsRaw(AEAudioFormat& format)
{
  IAE* ae = CServiceBroker::GetActiveAE();
  return ae && ae->SupportsRaw(format);
}

bool CWebAudioEngineTarget::Open(AEAudioFormat& format)
{
  IAE* ae = CServiceBroker::GetActiveAE();
  if (ae)
    m_stream = ae->MakeStream(format);
  return m_stream != nullptr;
}

void CWebAudioEngineTarget::Close()
{
  if (!m_stream)
    return;

  m_stream.get_deleter().setFinish(false);
  m_stream.reset();
}

unsigned int CWebAudioEngineTarget::AddData(const uint8_t* data, unsigned int frames)
{
  return m_stream->AddData(&data, 0, frames, nullptr);
}

void CWebAudioEngineTarget::Pause()
{
  m_stream->Pause();
}

void CWebAudioEngineTarget::Resume()
{
  m_stream->Resume();
}

void CWebAudioEngineTarget::Flush()
{
  m_stream->Flush();
}

double CWebAudioEngineTarget::GetDelay()
{
  return m_stream->GetDelay();
}

CWebAudioSink::CWebAudioSink(std::unique_ptr<IWebAudioTarget> target,
                             IWebAudioSinkObserver& observer,
                             Clock clock)
  : m_target(std::move(target)),
    m_observer(observer),
    m_clock(std::move(clock)),
    m_frame(MAX_IEC61937_PACKET)
{
}

CWebAudioSink::~CWebAudioSink()
{
  Close();
  delete[] m_parsed;
}

bool CWebAudioSink::IsDirect(WebAudioEncoding encoding, bool bigEndian)
{
  PcmLayout layout;
  return GetPcmLayout(encoding, bigEndian, layout) && IsEngineLayout(layout);
}

bool CWebAudioSink::SupportsPassthrough(WebAudioEncoding encoding, unsigned int sampleRate)
{
  const CAEStreamInfo::DataType type = RawType(encoding);
  if (type == CAEStreamInfo::STREAM_TYPE_NULL)
    return false;

  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_sampleRate = sampleRate;
  format.m_streamInfo.m_type = type;
  format.m_streamInfo.m_sampleRate = sampleRate;
  return m_target->SupportsRaw(format);
}

bool CWebAudioSink::SetFormat(const WebAudioFormat& format)
{
  Close();
  Flush();
  m_encoding = WebAudioEncoding::UNKNOWN;
  m_silent = false;
  m_format = AEAudioFormat();
  m_pcm = {};
  m_frameBytes = 0;
  m_wireFrameBytes = 0;

  PcmLayout pcm;
  if (!GetPcmLayout(format.encoding, format.bigEndian, pcm))
  {
    if (!SupportsPassthrough(format.encoding, format.sampleRate))
      return false;
    m_encoding = format.encoding;
    return true;
  }

  CAEChannelInfo layout;
  for (AEChannel channel : format.channels)
    layout += channel;

  if (format.channels.empty() || !layout.IsLayoutValid())
    return false;

  const auto channels = static_cast<unsigned int>(format.channels.size());
  m_encoding = format.encoding;
  m_format.m_dataFormat = pcm.format;
  m_format.m_sampleRate = format.sampleRate;
  m_format.m_channelLayout = layout;
  m_pcm = pcm;
  m_frameBytes = channels * pcm.engineBytes;
  m_wireFrameBytes = channels * pcm.wireBytes;
  if (!OpenTarget())
    BeSilent();
  return true;
}

void CWebAudioSink::Write(const uint8_t* data, size_t size)
{
  if (m_encoding == WebAudioEncoding::UNKNOWN)
    return;

  m_arrival = m_clock();
  if (m_pendingOffset)
  {
    m_pending.erase(m_pending.begin(), m_pending.begin() + m_pendingOffset);
    m_pendingOffset = 0;
  }
  if (IsPcm(m_encoding))
    AppendPcm(m_pcm, data, size, m_pending);
  else
    m_pending.insert(m_pending.end(), data, data + size);
  m_feedable = true;
}

void CWebAudioSink::Flush()
{
  if (m_target->IsOpen())
    m_target->Flush();
  m_pending.clear();
  m_pendingOffset = 0;
  m_packets.clear();
  m_parser.Reset();
  m_unaccounted = 0;
  m_consumed = 0;
  m_feedable = false;
  m_silentStart = 0;
  m_silentUnits = 0;
  m_silentRate = 0;
  m_silentLeft = 0;
}

void CWebAudioSink::SetPaused(bool paused)
{
  if (m_silent && paused != m_paused)
  {
    const int64_t now = m_clock();
    if (paused)
    {
      m_silentLeft = std::max<int64_t>(0, SilentEnd() - now);
    }
    else
    {
      m_silentStart = now + m_silentLeft;
      m_silentUnits = 0;
      m_silentLeft = 0;
    }
  }

  m_paused = paused;
  if (!m_target->IsOpen())
    return;

  if (paused)
    m_target->Pause();
  else
    m_target->Resume();
}

void CWebAudioSink::Close()
{
  m_target->Close();
}

bool CWebAudioSink::Feed()
{
  return IsPcm(m_encoding) ? FeedPcm() : FeedRaw();
}

bool CWebAudioSink::FeedPcm()
{
  if (!m_target->IsOpen() && !m_silent)
  {
    m_pending.clear();
    m_pendingOffset = 0;
    m_feedable = false;
    return false;
  }

  const size_t available = m_pending.size() - m_pendingOffset;
  const unsigned int frames = available / m_frameBytes;
  if (frames == 0)
  {
    m_feedable = false;
    return false;
  }

  // what is consumed silently has to have played before the target is asked again
  if (m_silent && IsSilentlyPlaying())
    return false;
  if (m_silent && !OpenTarget())
  {
    PlaySilently(frames, m_format.m_sampleRate);
    m_pendingOffset += static_cast<size_t>(frames) * m_frameBytes;
    m_consumed += static_cast<uint64_t>(frames) * m_wireFrameBytes;
    m_observer.OnWebAudioConsumed();
    m_feedable = false;
    return false;
  }

  const unsigned int added = m_target->AddData(m_pending.data() + m_pendingOffset, frames);
  const size_t fed = static_cast<size_t>(added) * m_frameBytes;
  m_pendingOffset += fed;
  m_consumed += static_cast<uint64_t>(added) * m_wireFrameBytes;
  m_observer.OnWebAudioConsumed();

  if (added == frames && available - fed < m_frameBytes)
  {
    m_feedable = false;
    return false;
  }
  return true;
}

bool CWebAudioSink::FeedRaw()
{
  while (true)
  {
    while (!m_packets.empty())
    {
      if (IsSilentlyPlaying())
        return false;

      const Packet& packet = m_packets.front();
      if (!AddPacket(packet))
      {
        if (m_target->IsOpen())
          return true;
        PlaySilently(packet.bytes, BurstBytesPerSecond(packet.info));
      }
      m_consumed += packet.bytes;
      m_packets.pop_front();
      m_observer.OnWebAudioConsumed();
    }

    if (!Unpack())
    {
      CountPadding();
      m_feedable = false;
      return false;
    }
  }
}

bool CWebAudioSink::Unpack()
{
  unsigned int offset = m_pendingOffset;
  const unsigned int size =
      CAEPackIEC61937::Unpack(m_pending.data(), m_pending.size(), &offset, m_frame.data());
  m_unaccounted += offset - m_pendingOffset;
  m_pendingOffset = offset;
  if (size == 0)
    return false;

  uint8_t* data = m_frame.data();
  unsigned int left = size;
  while (left)
  {
    unsigned int parsed = m_parsedCapacity;
    const int used = m_parser.AddData(data, left, &m_parsed, &parsed);
    m_parsedCapacity = std::max(m_parsedCapacity, parsed);
    data += used;
    left -= used;

    if (parsed)
    {
      m_packets.push_back({std::vector<uint8_t>(m_parsed, m_parsed + parsed),
                           m_parser.GetStreamInfo(), m_parser.GetSampleRate(),
                           m_parser.GetChannels(), m_unaccounted});
      m_unaccounted = 0;
    }
    else if (used == 0)
    {
      break;
    }
  }
  return true;
}

bool CWebAudioSink::AddPacket(const Packet& packet)
{
  if (!m_target->IsOpen() || !(m_format.m_streamInfo == packet.info) ||
      m_format.m_sampleRate != packet.sampleRate ||
      m_format.m_channelLayout.Count() != packet.channels)
  {
    Close();

    m_format = AEAudioFormat();
    m_format.m_dataFormat = AE_FMT_RAW;
    m_format.m_streamInfo = packet.info;
    m_format.m_sampleRate = packet.sampleRate;
    m_format.m_frameSize = 1;
    for (unsigned int i = 0; i < packet.channels; ++i)
      m_format.m_channelLayout += AE_CH_RAW;

    if (!OpenTarget())
    {
      BeSilent();
      return false;
    }
  }

  return m_target->AddData(packet.data.data(), packet.data.size()) > 0;
}

// the zeros that pad a burst to its repetition period arrive with it and play with it
void CWebAudioSink::CountPadding()
{
  const uint64_t padding = std::exchange(m_unaccounted, 0);
  if (padding == 0)
    return;

  if (m_silent && m_silentRate != 0)
    PlaySilently(padding, m_silentRate);
  m_consumed += padding;
  m_observer.OnWebAudioConsumed();
}

bool CWebAudioSink::OpenTarget()
{
  if (!m_target->Open(m_format))
    return false;
  if (m_paused)
    m_target->Pause();
  if (std::exchange(m_silent, false))
    CLog::Log(LOGINFO, "CWebAudioSink::{}: the audio engine plays the stream again", __FUNCTION__);
  return true;
}

// The audio engine takes a passthrough stream only while no other stream plays, and no other stream
// while a passthrough stream plays.
void CWebAudioSink::BeSilent()
{
  if (std::exchange(m_silent, true))
    return;

  m_silentStart = 0;
  m_silentUnits = 0;
  m_silentRate = 0;
  m_silentLeft = 0;
  CLog::Log(LOGINFO,
            "CWebAudioSink::{}: the audio engine takes no stream of this audio now, which plays "
            "silently in time until it does",
            __FUNCTION__);
}

bool CWebAudioSink::IsSilentlyPlaying() const
{
  return m_silent && m_clock() < SilentEnd();
}

int64_t CWebAudioSink::SilentEnd() const
{
  if (m_silentRate == 0)
    return m_silentStart;

  const uint64_t seconds = m_silentUnits / m_silentRate;
  const uint64_t rest = m_silentUnits % m_silentRate;
  return m_silentStart +
         static_cast<int64_t>(seconds * NS_PER_SECOND + rest * NS_PER_SECOND / m_silentRate);
}

void CWebAudioSink::PlaySilently(uint64_t units, uint64_t rate)
{
  // a device that ran dry plays what arrived since from its arrival on
  const int64_t end = SilentEnd();
  if (rate != m_silentRate || m_arrival > end)
  {
    m_silentStart = std::max(end, m_arrival);
    m_silentUnits = 0;
    m_silentRate = rate;
  }
  m_silentUnits += units;
}

double CWebAudioSink::GetDelay() const
{
  if (m_target->IsOpen())
    return m_target->GetDelay();
  if (!m_silent)
    return 0.0;

  const int64_t left = m_paused ? m_silentLeft : std::max<int64_t>(0, SilentEnd() - m_clock());
  return static_cast<double>(left) / NS_PER_SECOND;
}

std::optional<int64_t> CWebAudioSink::GetDeadline() const
{
  if (!m_silent || m_paused || !m_feedable)
    return {};
  return SilentEnd();
}
