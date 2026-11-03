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
#include "cores/AudioEngine/Utils/AEPackIEC61937.h"
#include "utils/log.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

using namespace KODI::WEB;

namespace
{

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
                             IWebAudioSinkObserver& observer)
  : m_target(std::move(target)),
    m_observer(observer),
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
  m_rawRefused = false;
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

  AEAudioFormat engine;
  engine.m_dataFormat = pcm.format;
  engine.m_sampleRate = format.sampleRate;
  engine.m_channelLayout = layout;
  if (format.channels.empty() || !layout.IsLayoutValid() || !m_target->Open(engine))
    return false;
  if (m_paused)
    m_target->Pause();

  const auto channels = static_cast<unsigned int>(format.channels.size());
  m_encoding = format.encoding;
  m_format = engine;
  m_pcm = pcm;
  m_frameBytes = channels * pcm.engineBytes;
  m_wireFrameBytes = channels * pcm.wireBytes;
  return true;
}

void CWebAudioSink::Write(const uint8_t* data, size_t size)
{
  if (m_encoding == WebAudioEncoding::UNKNOWN)
    return;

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
}

void CWebAudioSink::SetPaused(bool paused)
{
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
  if (!m_target->IsOpen())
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
      if (!AddPacket(m_packets.front()))
      {
        if (m_target->IsOpen())
          return true;
        m_packets.clear();
        m_feedable = false;
        return false;
      }
      m_consumed += m_packets.front().bytes;
      m_packets.pop_front();
      m_observer.OnWebAudioConsumed();
    }

    if (!Unpack())
    {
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

    if (!m_target->Open(m_format))
    {
      // the engine takes a passthrough stream once no other stream plays
      if (!std::exchange(m_rawRefused, true))
        CLog::Log(LOGERROR, "CWebAudioSink::{}: cannot open a passthrough stream", __FUNCTION__);
      return false;
    }
    if (m_paused)
      m_target->Pause();
  }

  return m_target->AddData(packet.data.data(), packet.data.size()) > 0;
}
