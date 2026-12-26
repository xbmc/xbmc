/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecProcessor.h"

#include "AddonVideoProcessor.h"
#include "DVDStreamInfo.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "rendering/RenderSystemTypes.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#endif

#include <climits>
#include <cstring>
#include <utility>

extern "C"
{
#include <libavutil/pixdesc.h>
}

namespace
{
VIDEO_PROCESSOR_COLOR GetColor(const VideoPicture& picture)
{
  VIDEO_PROCESSOR_COLOR color = {};
  color.space = static_cast<INPUTSTREAM_COLORSPACE>(picture.color_space);
  color.range =
      picture.color_range ? INPUTSTREAM_COLORRANGE_FULLRANGE : INPUTSTREAM_COLORRANGE_LIMITED;
  color.primaries = static_cast<INPUTSTREAM_COLORPRIMARIES>(picture.color_primaries);
  color.transfer = static_cast<INPUTSTREAM_COLORTRC>(picture.color_transfer);
  if (picture.hasDisplayMetadata && picture.displayMetadata.has_luminance)
  {
    color.max_luminance = static_cast<float>(av_q2d(picture.displayMetadata.max_luminance));
    color.min_luminance = static_cast<float>(av_q2d(picture.displayMetadata.min_luminance));
  }
  if (picture.hasLightMetadata)
  {
    color.max_cll = picture.lightMetadata.MaxCLL;
    color.max_fall = picture.lightMetadata.MaxFALL;
  }
  return color;
}

void SetColor(VideoPicture& picture, const VIDEO_PROCESSOR_COLOR& color)
{
  picture.color_space = static_cast<AVColorSpace>(color.space);
  picture.color_range = color.range == INPUTSTREAM_COLORRANGE_FULLRANGE;
  picture.color_primaries = static_cast<AVColorPrimaries>(color.primaries);
  picture.m_originalColorPrimaries = picture.color_primaries;
  picture.color_transfer = static_cast<AVColorTransferCharacteristic>(color.transfer);

  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;
  const bool hlg = picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  picture.hdrType = pq    ? StreamHdrType::HDR_TYPE_HDR10
                    : hlg ? StreamHdrType::HDR_TYPE_HLG
                          : StreamHdrType::HDR_TYPE_NONE;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  picture.doviRpu.reset();

  // The primaries of the mastering display stay those of the source
  picture.hasDisplayMetadata = pq && (picture.hasDisplayMetadata || color.max_luminance > 0.0f);
  picture.displayMetadata.has_luminance = color.max_luminance > 0.0f;
  picture.displayMetadata.max_luminance = av_d2q(color.max_luminance, INT_MAX);
  picture.displayMetadata.min_luminance = av_d2q(color.min_luminance, INT_MAX);
  picture.hasLightMetadata = pq && color.max_cll > 0;
  picture.lightMetadata.MaxCLL = color.max_cll;
  picture.lightMetadata.MaxFALL = color.max_fall;
}
} // namespace

bool CDVDVideoCodecProcessor::DescribePlanar(const VideoPicture& picture,
                                             VIDEO_PROCESSOR_STREAM& stream)
{
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(picture.videoBuffer->GetFormat());
  if (!desc || desc->nb_components != 3 || desc->log2_chroma_w != 1 || desc->log2_chroma_h != 1 ||
      desc->flags != AV_PIX_FMT_FLAG_PLANAR || desc->comp[2].plane != 2)
    return false;
  stream.layout = VIDEO_PROCESSOR_LAYOUT_PLANAR;
  stream.bit_depth = desc->comp[0].depth;
  return true;
}

void CDVDVideoCodecProcessor::Register(Describe describe)
{
  // Named to come before the decoders, which it opens itself
  CDVDFactoryCodec::RegisterHWVideoCodec(
      "addon_processor",
      [describe](CProcessInfo& processInfo) -> std::unique_ptr<CDVDVideoCodec>
      {
        const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
        if (settings->GetString(CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR).empty())
          return nullptr;
        return std::make_unique<CDVDVideoCodecProcessor>(processInfo, describe);
      });
}

bool CDVDVideoCodecProcessor::Open(CDVDStreamInfo& hints, CDVDCodecOptions& options)
{
  if (hints.stills || (hints.codecOptions & CODEC_UNPROCESSED))
    return false;

  hints.codecOptions |= CODEC_UNPROCESSED;
  m_decoder = CDVDFactoryCodec::CreateVideoCodec(hints, m_processInfo);
  hints.codecOptions &= ~CODEC_UNPROCESSED;
  if (!m_decoder)
    return false;

  m_name = std::string(m_decoder->GetName()) + "+processor";
  m_stereoMode = hints.stereo_mode;
  if (hints.fpsrate > 0 && hints.fpsscale > 0)
    m_sourceFps = static_cast<double>(hints.fpsrate) / hints.fpsscale;
  return true;
}

void CDVDVideoCodecProcessor::Clear()
{
  m_current.reset();
  m_next.reset();
  m_paired = false;
  if (m_processor)
    m_processor->Reset();
}

void CDVDVideoCodecProcessor::Reset()
{
  Clear();
  m_decoder->Reset();
}

void CDVDVideoCodecProcessor::Reopen()
{
  Clear();
  m_decoder->Reopen();
}

void CDVDVideoCodecProcessor::SetSpeed(int speed)
{
  m_normalSpeed = speed == DVD_PLAYSPEED_NORMAL || speed == DVD_PLAYSPEED_PAUSE ||
                  m_processInfo.IsTempoAllowed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL);
  if (m_paired && !m_normalSpeed)
  {
    m_current = std::move(m_next);
    m_paired = false;
  }
  m_decoder->SetSpeed(speed);
}

double CDVDVideoCodecProcessor::GetOutputFps() const
{
  return m_schedule ? m_processor->GetOutput().fps : 0.0;
}

VIDEO_PROCESSOR_STEREO CDVDVideoCodecProcessor::GetStereo(const VideoPicture& picture) const
{
  // In the order of CVideoPlayerVideo: the decoder, the user and the stream
  if (picture.stereoMode.empty())
  {
    const int mode = m_processInfo.GetVideoSettings().m_StereoMode;
    if (mode == static_cast<int>(RenderStereoMode::SPLIT_VERTICAL))
      return VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
    if (mode == static_cast<int>(RenderStereoMode::SPLIT_HORIZONTAL))
      return VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
  }

  const std::string& mode = picture.stereoMode.empty() ? m_stereoMode : picture.stereoMode;
  if (mode == "left_right" || mode == "right_left")
    return VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
  if (mode == "top_bottom" || mode == "bottom_top")
    return VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
  return VIDEO_PROCESSOR_STEREO_NONE;
}

bool CDVDVideoCodecProcessor::IsOpenFor(const VideoPicture& picture) const
{
  const VideoPicture& format = m_format.picture;
  return picture.videoBuffer && picture.videoBuffer->GetFormat() == format.pixelFormat &&
         format.IsSameParams(picture) && format.color_space == picture.color_space &&
         format.color_range == picture.color_range && format.colorBits == picture.colorBits &&
         m_stereo == GetStereo(picture);
}

bool CDVDVideoCodecProcessor::OpenProcessor(const VideoPicture& picture)
{
  // Mixed content would reconfigure the renderer at every change
  if (picture.iFlags & DVP_FLAG_INTERLACED)
  {
    m_interlaced = true;
    m_schedule.reset();
  }

  if (m_interlaced || !picture.videoBuffer)
    return false;

  if (IsOpenFor(picture))
    return m_processor != nullptr;

  VIDEO_PROCESSOR_STREAM stream = {};
  const bool supported = m_describe(picture, stream);
  // A dropped picture may have no data to tell by
  if (!supported && (picture.iFlags & DVP_FLAG_DROPPED))
    return false;

  m_format.picture.SetParams(picture);
  m_format.picture.pixelFormat = picture.videoBuffer->GetFormat();
  m_stereo = GetStereo(picture);
  m_processor.reset();
  m_schedule.reset();
  if (!supported)
    return false;

  stream.width = picture.iWidth;
  stream.height = picture.iHeight;
  stream.stereo = m_stereo;
  stream.fps = m_sourceFps;
  const RESOLUTION_INFO mode = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  stream.display = {static_cast<unsigned int>(mode.iScreenWidth),
                    static_cast<unsigned int>(mode.iScreenHeight), mode.fRefreshRate,
                    CServiceBroker::GetWinSystem()->IsHDRDisplay()};
  stream.color = GetColor(picture);

  m_processor = CAddonVideoProcessor::Create(stream);
  if (!m_processor)
    return false;

  const double fps = m_processor->GetOutput().fps;
  if (m_sourceFps > 0.0 && fps > 0.0 && fps != m_sourceFps)
    m_schedule.emplace(fps);
  return true;
}

void CDVDVideoCodecProcessor::Submit(VideoProcessorSource& source)
{
  CVideoBuffer& buffer = *source.picture.videoBuffer;
  uint8_t* data[YuvImage::MAX_PLANES] = {};
  int strides[YuvImage::MAX_PLANES] = {};
  buffer.GetPlanes(data);
  buffer.GetStrides(strides);

  VIDEO_PROCESSOR_PICTURE picture = {source.id, source.picture.pts, {}};
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
    picture.planes[i] = {data[i], strides[i], -1, 0, 0};

#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
  auto* drm = dynamic_cast<CVideoBufferDRMPRIME*>(&buffer);
  if (drm && !drm->AcquireDescriptor())
    drm = nullptr;
  if (drm)
  {
    const AVDRMFrameDescriptor& descriptor = *drm->GetDescriptor();
    for (int i = 0; i < descriptor.layers[0].nb_planes && i < YuvImage::MAX_PLANES; ++i)
    {
      const AVDRMPlaneDescriptor& plane = descriptor.layers[0].planes[i];
      const AVDRMObjectDescriptor& object = descriptor.objects[plane.object_index];
      picture.planes[i] = {data[i], static_cast<int>(plane.pitch), object.fd,
                           static_cast<unsigned int>(plane.offset), object.format_modifier};
    }
  }
#endif

  buffer.SyncStart();
  m_processor->Submit(picture);
  buffer.SyncEnd();
#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
  if (drm)
    drm->ReleaseDescriptor();
#endif
}

bool CDVDVideoCodecProcessor::IsPair() const
{
  const double duration = m_next->picture.pts - m_current->picture.pts;
  const double expected = DVD_TIME_BASE / m_sourceFps;
  return duration > expected * 0.5 && duration < expected * 1.6 &&
         !(m_next->picture.iFlags & (DVP_FLAG_DROPPED | DVP_FLAG_INTERLACED)) &&
         IsOpenFor(m_next->picture);
}

void CDVDVideoCodecProcessor::Output(VideoPicture* picture)
{
  const VIDEO_PROCESSOR_STREAM& stream = m_processor->GetStream();
  const VIDEO_PROCESSOR_OUTPUT& output = m_processor->GetOutput();

  auto buffer = std::make_shared<CVideoBufferProcessed>();
  buffer->Acquire(buffer);
  buffer->processor = m_processor;
  buffer->current = m_current;

  picture->SetParams(m_current->picture);
  picture->videoBuffer = buffer.get();
  if (m_paired)
  {
    buffer->next = m_next;
    buffer->position = m_schedule->Position(m_current->picture.pts, m_next->picture.pts);
    picture->pts = m_schedule->Pts();
    picture->dts = DVD_NOPTS_VALUE;
    picture->iDuration = m_schedule->Interval();
    picture->iRepeatPicture = 0;
  }

  picture->iDisplayWidth = picture->iDisplayWidth * output.width / stream.width;
  picture->iDisplayHeight = picture->iDisplayHeight * output.height / stream.height;
  picture->iWidth = output.width;
  picture->iHeight = output.height;
  if (std::memcmp(&output.color, &stream.color, sizeof(output.color)) != 0)
    SetColor(*picture, output.color);
  buffer->output.SetParams(*picture);
}

CDVDVideoCodec::VCReturn CDVDVideoCodecProcessor::Fetch()
{
  auto source = std::make_shared<VideoProcessorSource>();
  const VCReturn ret = m_decoder->GetPicture(&source->picture);
  if (ret == VC_PICTURE)
  {
    source->id = ++m_lastId;
    // Renderers guess an unknown matrix from the size, which the add-on can change
    VideoPicture& picture = source->picture;
    if (picture.color_space == AVCOL_SPC_UNSPECIFIED)
      picture.color_space =
          picture.iWidth > 1024 || picture.iHeight >= 600 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
    m_next = std::move(source);
  }
  return ret;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecProcessor::GetPicture(VideoPicture* picture)
{
  if (!m_current)
  {
    if (!m_next)
    {
      if (const VCReturn ret = Fetch(); ret != VC_PICTURE)
        return ret;
    }
    m_current = std::move(m_next);

    if (!OpenProcessor(m_current->picture))
    {
      picture->CopyRef(m_current->picture);
      m_current.reset();
      return VC_PICTURE;
    }

    // Not shown, but the renderer stays only when it gets the same kind of buffer
    if (m_current->picture.iFlags & DVP_FLAG_DROPPED)
    {
      Output(picture);
      m_current.reset();
      return VC_PICTURE;
    }

    Submit(*m_current);
    if (m_schedule)
      m_schedule->Start(m_current->picture.pts);
  }

  if (m_schedule && m_normalSpeed && !m_next)
  {
    const VCReturn ret = Fetch();
    if (ret != VC_PICTURE && ret != VC_EOF)
      return ret;

    m_paired = m_next && IsPair();
    if (m_paired)
      Submit(*m_next);
  }

  if (!m_paired)
  {
    Output(picture);
    m_current.reset();
    return VC_PICTURE;
  }

  VCReturn ret = VC_NONE;
  if (m_schedule->IsDue(m_next->picture.pts))
  {
    Output(picture);
    m_schedule->Advance();
    ret = VC_PICTURE;
  }
  if (!m_schedule->IsDue(m_next->picture.pts))
  {
    m_current = std::move(m_next);
    m_paired = false;
  }
  return ret;
}
