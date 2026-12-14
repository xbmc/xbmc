/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecFFmpeg.h"

#include "DVDCodecs/DVDCodecs.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDStreamInfo.h"
#ifdef HAVE_LIBPOSTPROC
#include "DVDVideoPPFFmpeg.h"
#endif
#include "ServiceBroker.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoSettings.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/BitStream/DolbyVisionRpu.h"
#include "utils/CPUInfo.h"
#include "utils/StringUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <cstdio>
#include <iterator>
#include <memory>
#include <mutex>

#if defined(TARGET_SWITCH)
#include <libavutil/hwcontext.h>
#endif

extern "C" {
#include <libavcodec/defs.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/video_enc_params.h>
}

#ifndef TARGET_POSIX
#define RINT(x) ((x) >= 0 ? ((int)((x) + 0.5)) : ((int)((x) - 0.5)))
#else
#include <math.h>
#define RINT lrint
#endif

enum DecoderState
{
  STATE_NONE,
  STATE_SW_SINGLE,
  STATE_HW_SINGLE,
  STATE_HW_FAILED,
  STATE_SW_MULTI
};

enum EFilterFlags {
  FILTER_NONE                =  0x0,
  FILTER_DEINTERLACE_BWDIF   =  0x1,  //< use first deinterlace mode
  FILTER_DEINTERLACE_ANY     =  0xf,  //< use any deinterlace mode
  FILTER_DEINTERLACE_FLAGGED = 0x10,  //< only deinterlace flagged frames
  FILTER_DEINTERLACE_HALFED  = 0x20,  //< do half rate deinterlacing
  FILTER_ROTATE              = 0x40,  //< rotate image according to the codec hints
};

//------------------------------------------------------------------------------
// Video Buffers
//------------------------------------------------------------------------------

class CVideoBufferFFmpeg : public CVideoBuffer
{
public:
  CVideoBufferFFmpeg(IVideoBufferPool &pool, int id);
  ~CVideoBufferFFmpeg() override;
  void GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES]) override;
  void GetStrides(int(&strides)[YuvImage::MAX_PLANES]) override;

  void SetRef(AVFrame *frame);
  void Unref();

protected:
  AVFrame* m_pFrame;
};

CVideoBufferFFmpeg::CVideoBufferFFmpeg(IVideoBufferPool &pool, int id)
: CVideoBuffer(id)
{
  m_pFrame = av_frame_alloc();
}

CVideoBufferFFmpeg::~CVideoBufferFFmpeg()
{
  av_frame_free(&m_pFrame);
}

void CVideoBufferFFmpeg::GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES])
{
  planes[0] = m_pFrame->data[0];
  planes[1] = m_pFrame->data[1];
  planes[2] = m_pFrame->data[2];
}

void CVideoBufferFFmpeg::GetStrides(int(&strides)[YuvImage::MAX_PLANES])
{
  strides[0] = m_pFrame->linesize[0];
  strides[1] = m_pFrame->linesize[1];
  strides[2] = m_pFrame->linesize[2];
}

void CVideoBufferFFmpeg::SetRef(AVFrame *frame)
{
  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, frame);
  m_pixFormat = (AVPixelFormat)m_pFrame->format;
}

void CVideoBufferFFmpeg::Unref()
{
  av_frame_unref(m_pFrame);
}

//------------------------------------------------------------------------------

class CVideoBufferPoolFFmpeg : public IVideoBufferPool
{
public:
  ~CVideoBufferPoolFFmpeg() override;
  void Return(int id) override;
  CVideoBuffer* Get() override;

protected:
  CCriticalSection m_critSection;
  std::vector<CVideoBufferFFmpeg*> m_all;
  std::deque<int> m_used;
  std::deque<int> m_free;
};

CVideoBufferPoolFFmpeg::~CVideoBufferPoolFFmpeg()
{
  for (auto buf : m_all)
  {
    delete buf;
  }
}

CVideoBuffer* CVideoBufferPoolFFmpeg::Get()
{
  std::unique_lock lock(m_critSection);

  CVideoBufferFFmpeg *buf = nullptr;
  if (!m_free.empty())
  {
    int idx = m_free.front();
    m_free.pop_front();
    m_used.push_back(idx);
    buf = m_all[idx];
  }
  else
  {
    int id = m_all.size();
    buf = new CVideoBufferFFmpeg(*this, id);
    m_all.push_back(buf);
    m_used.push_back(id);
  }

  buf->Acquire(GetPtr());
  return buf;
}

void CVideoBufferPoolFFmpeg::Return(int id)
{
  std::unique_lock lock(m_critSection);

  m_all[id]->Unref();
  auto it = m_used.begin();
  while (it != m_used.end())
  {
    if (*it == id)
    {
      m_used.erase(it);
      break;
    }
    else
      ++it;
  }
  m_free.push_back(id);
}

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

CDVDVideoCodecFFmpeg::CDropControl::CDropControl()
{
  Reset(true);
}

void CDVDVideoCodecFFmpeg::CDropControl::Reset(bool init)
{
  m_lastPTS = AV_NOPTS_VALUE;

  if (init || m_state != VALID)
  {
    m_count = 0;
    m_diffPTS = 0;
    m_state = INIT;
  }
}

void CDVDVideoCodecFFmpeg::CDropControl::Process(int64_t pts, bool drop)
{
  if (m_state == INIT)
  {
    if (pts != AV_NOPTS_VALUE && m_lastPTS != AV_NOPTS_VALUE)
    {
      m_diffPTS += pts - m_lastPTS;
      m_count++;
    }
    if (m_count > 10)
    {
      m_diffPTS = m_diffPTS / m_count;
      if (m_diffPTS > 0)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: calculated diff time: {}",
                  m_diffPTS);
        m_state = CDropControl::VALID;
        m_count = 0;
      }
    }
  }
  else if (m_state == VALID && !drop)
  {
    if (std::abs(pts - m_lastPTS - m_diffPTS) > m_diffPTS * 0.2)
    {
      m_count++;
      if (m_count > 5)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: lost diff");
        Reset(true);
      }
    }
    else
      m_count = 0;
  }
  m_lastPTS = pts;
}

enum AVPixelFormat CDVDVideoCodecFFmpeg::GetFormat(struct AVCodecContext * avctx, const AVPixelFormat * fmt)
{
  ICallbackHWAccel *cb = static_cast<ICallbackHWAccel*>(avctx->opaque);
  CDVDVideoCodecFFmpeg* ctx  = dynamic_cast<CDVDVideoCodecFFmpeg*>(cb);

  const char* pixFmtName = av_get_pix_fmt_name(*fmt);

  ctx->m_processInfo.SetVideoDimensions(avctx->coded_width, avctx->coded_height);

  // if frame threading is enabled hw accel is not allowed
  // 2nd condition:
  // fix an ffmpeg issue here, it calls us with an invalid profile
  // then a 2nd call with a valid one
  if (ctx->m_decoderState != STATE_HW_SINGLE ||
      (avctx->codec_id == AV_CODEC_ID_VC1 && avctx->profile == AV_PROFILE_UNKNOWN))
  {
    AVPixelFormat defaultFmt = avcodec_default_get_format(avctx, fmt);
    pixFmtName = av_get_pix_fmt_name(defaultFmt);
    ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
    ctx->m_processInfo.SetSwDeinterlacingMethods();
    return defaultFmt;
  }

  // FFmpeg asks again on every SPS change, even if the decoder could carry on
  if (ctx->HasHardware())
  {
    for (const AVPixelFormat* cur = fmt; *cur != AV_PIX_FMT_NONE; cur++)
    {
      if (ctx->m_pHardware->Reuse(avctx, *cur))
        return *cur;
    }
  }
#if defined(TARGET_SWITCH)
  // The Tegra decoder offers its hardware format first; take it and let
  // GetPicture() copy the frame back to NV12. HEVC only for now: H.264 stays on
  // the proven software path so a hw bug cannot regress working playback.
  if (avctx->codec_id == AV_CODEC_ID_HEVC)
  {
    for (const AVPixelFormat* p = fmt; *p != AV_PIX_FMT_NONE; ++p)
    {
      if (*p == AV_PIX_FMT_NVTEGRA)
      {
        ctx->m_processInfo.SetVideoPixelFormat("nvtegra");
        // m_nvtegraHw records that the frames come from NVDEC even though the
        // AVCodecContext stays software (the frames are transferred to NV12).
        // UpdateName() re-applies it, because it would otherwise report software
        // from m_pHardware == nullptr.
        ctx->m_nvtegraHw = true;
        ctx->m_processInfo.SetVideoDecoderName("nvtegra", true);
        CLog::Log(LOGDEBUG, "NVTEGRA: hardware decode format selected");
        return AV_PIX_FMT_NVTEGRA;
      }
    }
  }
#endif

  // hardware decoder de-selected, restore standard ffmpeg
  if (ctx->HasHardware())
  {
    ctx->SetHardware(nullptr);
    avctx->get_buffer2 = avcodec_default_get_buffer2;
    avctx->slice_flags = 0;
    av_buffer_unref(&avctx->hw_frames_ctx);
  }

  const AVPixelFormat * cur = fmt;
  while (*cur != AV_PIX_FMT_NONE)
  {
    pixFmtName = av_get_pix_fmt_name(*cur);

    auto hwaccels = CDVDFactoryCodec::GetHWAccels();
    for (auto &hwaccel : hwaccels)
    {
      IHardwareDecoder *pDecoder(CDVDFactoryCodec::CreateVideoCodecHWAccel(hwaccel, ctx->m_hints,
                                                                           ctx->m_processInfo, *cur));
      if (pDecoder)
      {
        if (pDecoder->Open(avctx, ctx->m_pCodecContext, *cur))
        {
          ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
          ctx->SetHardware(pDecoder);
          return *cur;
        }
        pDecoder->Release();
      }
    }
    cur++;
  }

  ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
  ctx->m_decoderState = STATE_HW_FAILED;
  return avcodec_default_get_format(avctx, fmt);
}

CDVDVideoCodecFFmpeg::CDVDVideoCodecFFmpeg(CProcessInfo& processInfo)
  : CDVDVideoCodec(processInfo),
    m_videoBufferPool(std::make_shared<CVideoBufferPoolFFmpeg>())
#ifdef HAVE_LIBPOSTPROC
    ,
    m_postProc(std::make_unique<CDVDVideoPPFFmpeg>())
#endif
{
  m_decoderState = STATE_NONE;
}

CDVDVideoCodecFFmpeg::~CDVDVideoCodecFFmpeg()
{
  Dispose();
}

bool CDVDVideoCodecFFmpeg::Open(CDVDStreamInfo &hints, CDVDCodecOptions &options)
{
  if (hints.cryptoSession)
  {
    CLog::Log(LOGERROR,"CDVDVideoCodecFFmpeg::Open() CryptoSessions unsupported!");
    return false;
  }

  m_hints = hints;
  m_options = options;

  const int doviProfile = hints.dovi.dv_profile;
  m_exportDoviRpu =
      (doviProfile == 5 || doviProfile == 7 || doviProfile == 8 || doviProfile == 10) &&
      m_processInfo.WantsDolbyVisionRpu();
  m_av1DoviRpus.clear();
#if defined(TARGET_SWITCH)
  // NVDEC: create the Tegra hardware device once per decoder. The decoder then
  // offers AV_PIX_FMT_NVTEGRA in get_format; GetPicture() transfers each frame to
  // NV12 so the normal renderer path is unchanged.
  if (!(hints.codecOptions & CODEC_FORCE_SOFTWARE) && !m_hwDeviceCtx && !m_nvtegraFailed &&
      hints.codec == AV_CODEC_ID_HEVC)
  {
    const int rc =
        av_hwdevice_ctx_create(&m_hwDeviceCtx, AV_HWDEVICE_TYPE_NVTEGRA, nullptr, nullptr, 0);
    CLog::Log(LOGDEBUG, "NVTEGRA: device context rc={}", rc);
    if (rc < 0)
      m_hwDeviceCtx = nullptr;
  }
#endif

  const AVCodec* pCodec = nullptr;

  m_iOrientation = hints.orientation;

  m_formats.clear();
  m_formats = m_processInfo.GetPixFormats();
#if LIBAVFILTER_BUILD < AV_VERSION_INT(10, 6, 100)
  m_formats.push_back(AV_PIX_FMT_NONE); /* always add none to get a terminated list in ffmpeg world */
#endif
  m_processInfo.SetSwDeinterlacingMethods();
  m_processInfo.SetVideoInterlaced(false);

  // libdav1d av1 sw decoding is implemented as a separate decoder
  // in ffmpeg which is always found first when calling `avcodec_find_decoder`.
  // To get hwaccels we look for decoders registered for `av1` (unless sw decoding is enforced).
  // The decoder state check is needed to successfully fallback to sw decoding if
  // necessary (on retry).
  if (hints.codec == AV_CODEC_ID_AV1 && m_decoderState != STATE_HW_FAILED &&
      !(hints.codecOptions & CODEC_FORCE_SOFTWARE))
    pCodec = avcodec_find_decoder_by_name("av1");

  if (!pCodec)
    pCodec = avcodec_find_decoder(hints.codec);

  if(pCodec == NULL)
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::Open() Unable to find codec {}", hints.codec);
    return false;
  }

  CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::Open() Using codec: {}",
            pCodec->long_name ? pCodec->long_name : pCodec->name);

  m_pCodecContext = avcodec_alloc_context3(pCodec);
  if (!m_pCodecContext)
    return false;

#if defined(TARGET_SWITCH)
  if (m_hwDeviceCtx)
    m_pCodecContext->hw_device_ctx = av_buffer_ref(m_hwDeviceCtx);
#endif
  m_pCodecContext->opaque = static_cast<ICallbackHWAccel*>(this);
  m_pCodecContext->debug = 0;
  m_pCodecContext->workaround_bugs = FF_BUG_AUTODETECT;
  m_pCodecContext->get_format = GetFormat;
  m_pCodecContext->codec_tag = hints.codec_tag;

#if LIBAVCODEC_VERSION_MAJOR >= 60
  m_pCodecContext->flags = AV_CODEC_FLAG_COPY_OPAQUE;
#endif

  if (hints.codecOptions & CODEC_EXPORT_FILM_GRAIN)
    m_pCodecContext->export_side_data |= AV_CODEC_EXPORT_DATA_FILM_GRAIN;

  // setup threading model
  if (!(hints.codecOptions & CODEC_FORCE_SOFTWARE))
  {
    if (m_decoderState == STATE_NONE)
    {
      m_decoderState = STATE_HW_SINGLE;
    }
    else
    {
      int num_threads = CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2;
      num_threads = std::max(1, std::min(num_threads, 16));
      m_pCodecContext->thread_count = num_threads;
      m_decoderState = STATE_SW_MULTI;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - open frame threaded with {} threads",
                num_threads);
    }
  }
  else
    m_decoderState = STATE_SW_SINGLE;

  // if we don't do this, then some codecs seem to fail.
  m_pCodecContext->coded_height = hints.height;
  m_pCodecContext->coded_width = hints.width;
  m_pCodecContext->bits_per_coded_sample = hints.bitsperpixel;
  m_pCodecContext->bits_per_raw_sample = hints.bitdepth;

  if (hints.extradata)
  {
    m_pCodecContext->extradata =
        (uint8_t*)av_mallocz(hints.extradata.GetSize() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (m_pCodecContext->extradata)
    {
      m_pCodecContext->extradata_size = hints.extradata.GetSize();
      memcpy(m_pCodecContext->extradata, hints.extradata.GetData(), hints.extradata.GetSize());
    }
  }

  // advanced setting override for skip loop filter (see avcodec.h for valid options)
  //! @todo allow per video setting?
  int iSkipLoopFilter = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iSkipLoopFilter;
  if (iSkipLoopFilter != 0)
  {
    m_pCodecContext->skip_loop_filter = static_cast<AVDiscard>(iSkipLoopFilter);
  }

  m_keyframesOnly = (hints.codecOptions & CODEC_KEYFRAMES_ONLY) != 0;
  if (m_keyframesOnly)
  {
    m_pCodecContext->skip_frame = AVDISCARD_NONKEY;
    m_pCodecContext->skip_loop_filter = AVDISCARD_ALL;
  }

  // set any special options
  for(std::vector<CDVDCodecOption>::iterator it = options.m_keys.begin(); it != options.m_keys.end(); ++it)
  {
    av_opt_set(m_pCodecContext, it->m_name.c_str(), it->m_value.c_str(), 0);
  }

  int openResult = avcodec_open2(m_pCodecContext, pCodec, nullptr);
#if defined(TARGET_SWITCH)
  // Safety net: if the NVDEC path cannot initialise, drop it and open in software
  // rather than failing playback outright.
  if (openResult < 0 && m_pCodecContext->hw_device_ctx)
  {
    CLog::Log(LOGWARNING, "CDVDVideoCodecFFmpeg: NVTEGRA open failed, retrying in software");
    av_buffer_unref(&m_pCodecContext->hw_device_ctx);
    av_buffer_unref(&m_hwDeviceCtx);
    m_nvtegraHw = false;
    m_nvtegraFailed = true;
    // Software decoding needs the frame-threaded state; STATE_HW_FAILED would
    // make the first GetPicture() reopen this decoder and retry NVDEC forever.
    m_pCodecContext->thread_count =
        std::max(1, std::min(CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2, 16));
    m_decoderState = STATE_SW_MULTI;
    openResult = avcodec_open2(m_pCodecContext, pCodec, nullptr);
  }
#endif
  if (openResult < 0)
  {
    CLog::Log(LOGDEBUG,"CDVDVideoCodecFFmpeg::Open() Unable to open codec");
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pFrame = av_frame_alloc();
  if (!m_pFrame)
  {
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pDecodedFrame = av_frame_alloc();
  if (!m_pDecodedFrame)
  {
    av_frame_free(&m_pFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pFilterFrame = av_frame_alloc();
  if (!m_pFilterFrame)
  {
    av_frame_free(&m_pFrame);
    av_frame_free(&m_pDecodedFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  UpdateName();
  const char* pixFmtName = av_get_pix_fmt_name(m_pCodecContext->pix_fmt);
  m_processInfo.SetVideoDimensions(m_pCodecContext->coded_width, m_pCodecContext->coded_height);
  m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");

  m_dropCtrl.Reset(true);
  m_eof = false;
  return true;
}

void CDVDVideoCodecFFmpeg::Dispose()
{
  av_frame_free(&m_pFrame);
  av_frame_free(&m_pDecodedFrame);
  av_frame_free(&m_pFilterFrame);
#if defined(TARGET_SWITCH)
  av_frame_free(&m_pTransferFrame);
  av_frame_free(&m_pConvertFrame);
  if (m_pSwsCtx)
  {
    sws_freeContext(m_pSwsCtx);
    m_pSwsCtx = nullptr;
  }
  av_buffer_unref(&m_hwDeviceCtx);
#endif
  avcodec_free_context(&m_pCodecContext);

  if (m_pHardware)
  {
    m_pHardware->Release();
    m_pHardware = nullptr;
  }

  FilterClose();
}

void CDVDVideoCodecFFmpeg::SetFilters()
{
  // ask codec to do deinterlacing if possible
  EINTERLACEMETHOD mInt = m_processInfo.GetVideoSettings().m_InterlaceMethod;

  if (!m_processInfo.Supports(mInt))
    mInt = m_processInfo.GetFallbackDeintMethod();

  unsigned int filters = 0;

  if (mInt != VS_INTERLACEMETHOD_NONE && m_interlaced)
  {
    if (mInt == VS_INTERLACEMETHOD_DEINTERLACE)
      filters = FILTER_DEINTERLACE_ANY;
    else if (mInt == VS_INTERLACEMETHOD_DEINTERLACE_HALF)
      filters = FILTER_DEINTERLACE_ANY | FILTER_DEINTERLACE_HALFED;

    if (filters)
      filters |= FILTER_DEINTERLACE_FLAGGED;
  }

  if (m_codecControlFlags & DVD_CODEC_CTRL_ROTATE)
    filters |= FILTER_ROTATE;

  m_filters_next.clear();

  if (filters & FILTER_ROTATE)
  {
    switch(m_iOrientation)
    {
      case 90:
        m_filters_next += "transpose=1";
        break;
      case 180:
        m_filters_next += "vflip,hflip";
        break;
      case 270:
        m_filters_next += "transpose=2";
        break;
      default:
        break;
      }
  }

  if (filters & FILTER_DEINTERLACE_BWDIF)
  {
    if (filters & FILTER_DEINTERLACE_HALFED)
      m_filters_next = "bwdif=0:-1";
    else
      m_filters_next = "bwdif=1:-1";

    if (filters & FILTER_DEINTERLACE_FLAGGED)
      m_filters_next += ":1";
  }
}

void CDVDVideoCodecFFmpeg::UpdateName()
{
  if(m_pCodecContext->codec->name)
    m_name = std::string("ff-") + m_pCodecContext->codec->name;
  else
    m_name = "ffmpeg";

  if(m_pHardware)
    m_name += "-" + m_pHardware->Name();
#if defined(TARGET_SWITCH)
  else if (m_nvtegraHw)
    m_name += "-nvtegra";
#endif

#if defined(TARGET_SWITCH)
  // NVDEC runs inside a normal software AVCodecContext, so m_pHardware is null
  // while the decode is still hardware. Without this, ProcessInfo (and therefore
  // CDataCacheCore::IsVideoHwDecoder) reports software.
  m_processInfo.SetVideoDecoderName(m_name, m_pHardware != nullptr || m_nvtegraHw);
#else
  m_processInfo.SetVideoDecoderName(m_name, m_pHardware ? true : false);
#endif

  CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - Updated codec: {}", m_name);
}

#if LIBAVCODEC_VERSION_MAJOR < 60
union pts_union
{
  double pts_d;
  int64_t pts_i;
};

static int64_t pts_dtoi(double pts)
{
  pts_union u;
  u.pts_d = pts;
  return u.pts_i;
}
#endif

bool CDVDVideoCodecFFmpeg::AddData(const DemuxPacket &packet)
{
  if (!m_pCodecContext)
    return true;

  if (!packet.pData)
    return true;

  if (m_eof)
  {
    Reset();
  }

  if (packet.recoveryPoint)
    m_started = true;

  m_dts = packet.dts;

#if LIBAVCODEC_VERSION_MAJOR < 60
  m_pCodecContext->reordered_opaque = pts_dtoi(packet.pts);
#endif

  AVPacket* avpkt = av_packet_alloc();
  if (!avpkt)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
              strerror(errno));
    return false;
  }

  avpkt->data = packet.pData;
  avpkt->size = packet.iSize;
  avpkt->dts = (packet.dts == DVD_NOPTS_VALUE)
                   ? AV_NOPTS_VALUE
                   : static_cast<int64_t>(packet.dts / DVD_TIME_BASE * AV_TIME_BASE);
  avpkt->pts = (packet.pts == DVD_NOPTS_VALUE)
                   ? AV_NOPTS_VALUE
                   : static_cast<int64_t>(packet.pts / DVD_TIME_BASE * AV_TIME_BASE);
  avpkt->side_data = static_cast<AVPacketSideData*>(packet.pSideData);
  avpkt->side_data_elems = packet.iSideDataElems;

  // FFmpeg doesn't export the AV1 RPU, so keep it for the frame with the same pts
  if (m_exportDoviRpu && m_hints.codec == AV_CODEC_ID_AV1 && avpkt->pts != AV_NOPTS_VALUE)
  {
    std::vector<uint8_t> rpu = KODI::UTILS::DOLBYVISION::ExtractAv1Rpu(packet.pData, packet.iSize);
    if (!rpu.empty())
    {
      m_av1DoviRpus[avpkt->pts] = std::move(rpu);
      if (m_av1DoviRpus.size() > 64)
        m_av1DoviRpus.erase(m_av1DoviRpus.begin());
    }
  }

  int ret = avcodec_send_packet(m_pCodecContext, avpkt);

  //! @todo: properly handle avpkt side_data. this works around our improper use of the side_data
  // as we pass pointers to ffmpeg allocated memory for the side_data. we should really be allocating
  // and storing our own AVPacket. This will require some extensive changes.
  av_buffer_unref(&avpkt->buf);
  av_free(avpkt);

  // try again
  if (ret == AVERROR(EAGAIN))
  {
    return false;
  }
  // error
  else if (ret)
  {
    // handle VC_NOBUFFER error for hw accel
    if (m_pHardware)
    {
      int result = m_pHardware->Check(m_pCodecContext);
      if (result == VC_NOBUFFER)
      {
        return false;
      }
    }
  }

  m_iLastKeyframe++;
  // put a limit on convergence count to avoid huge mem usage on streams without keyframes
  if (m_iLastKeyframe > 300)
    m_iLastKeyframe = 300;

  m_startedInput = true;

  return true;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetPicture(VideoPicture* pVideoPicture)
{
  if (!m_startedInput)
  {
    return VC_BUFFER;
  }
  else if (m_eof)
  {
    return VC_EOF;
  }

  // handle hw accelerators first, they may have frames ready
  if (m_pHardware)
  {
    int flags = m_codecControlFlags;
    flags &= ~DVD_CODEC_CTRL_DRAIN;
    m_pHardware->SetCodecControl(flags);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, nullptr);
    if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        return VC_PICTURE;
      }
      else
        return VC_ERROR;
    }
    else if (ret == VC_BUFFER)
      ;
    else if (ret == VC_FATAL)
      return HandleHwFatal();
    else
      return ret;
  }
  else if (m_pFilterGraph && !m_filterEof)
  {
    CDVDVideoCodec::VCReturn ret = FilterProcess(nullptr);
    if (ret == VC_PICTURE)
    {
      if (!SetPictureParams(pVideoPicture))
        return VC_ERROR;
      return VC_PICTURE;
    }
    else if (ret == VC_BUFFER)
      ;
    else
      return ret;
  }

  // process ffmpeg
  if (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN)
  {
    AVPacket* avpkt = av_packet_alloc();
    if (!avpkt)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
                strerror(errno));
      return VC_ERROR;
    }
    avpkt->data = nullptr;
    avpkt->size = 0;
    avpkt->dts = AV_NOPTS_VALUE;
    avpkt->pts = AV_NOPTS_VALUE;
    avcodec_send_packet(m_pCodecContext, avpkt);

    av_packet_free(&avpkt);
  }

  int ret = avcodec_receive_frame(m_pCodecContext, m_pDecodedFrame);

#if defined(TARGET_SWITCH)
  // NVDEC returns surfaces, not CPU frames: copy to NV12 so every downstream
  // consumer (SetPictureParams, the GLES renderer) keeps working unchanged.
  if (ret >= 0 && m_pDecodedFrame->format == AV_PIX_FMT_NVTEGRA)
  {
    if (!m_pTransferFrame)
      m_pTransferFrame = av_frame_alloc();

    bool transferred = false;
    bool transferFailed = false;
    if (m_pTransferFrame)
    {
      av_frame_unref(m_pTransferFrame);

      // Ask the hardware frames context which software format it can produce:
      // 8-bit HEVC gives NV12, 10-bit gives P010. Hardcoding NV12 silently fails
      // on 10-bit content (audio plays, no video).
      AVPixelFormat swFormat = AV_PIX_FMT_NV12;
      if (m_pDecodedFrame->hw_frames_ctx)
      {
        const auto* hwfc =
            reinterpret_cast<const AVHWFramesContext*>(m_pDecodedFrame->hw_frames_ctx->data);
        if (hwfc && hwfc->sw_format != AV_PIX_FMT_NONE)
          swFormat = hwfc->sw_format;
      }

      m_pTransferFrame->format = swFormat;
      m_pTransferFrame->width = m_pDecodedFrame->width;
      m_pTransferFrame->height = m_pDecodedFrame->height;

      const int bufRet = av_frame_get_buffer(m_pTransferFrame, 0);
      int xferRet = AVERROR(EINVAL);
      if (bufRet >= 0)
        xferRet = av_hwframe_transfer_data(m_pTransferFrame, m_pDecodedFrame, 0);

      if (bufRet >= 0 && xferRet >= 0)
      {
        // transfer_data moves pixels only; timestamps live in the frame props and
        // are required for A/V sync.
        av_frame_copy_props(m_pTransferFrame, m_pDecodedFrame);
        transferred = true;

        // The renderer has no 10-bit path here: Main 10 content arrives as P010.
        // Convert to 8-bit NV12 (cheap next to the decode itself) so it renders.
        if (swFormat == AV_PIX_FMT_P010LE || swFormat == AV_PIX_FMT_P010BE)
        {
          if (!m_pConvertFrame)
            m_pConvertFrame = av_frame_alloc();

          const int w = m_pDecodedFrame->width;
          const int h = m_pDecodedFrame->height;
          // getCachedContext reuses the scaler while the geometry matches and
          // rebuilds it after a mid-stream resolution change, instead of running
          // sws_scale with the first frame's size.
          SwsContext* scaler =
              sws_getCachedContext(m_pSwsCtx, w, h, swFormat, w, h, AV_PIX_FMT_NV12, SWS_BILINEAR,
                                   nullptr, nullptr, nullptr);
          if (scaler != m_pSwsCtx)
          {
            m_pSwsCtx = scaler;
            CLog::Log(m_pSwsCtx ? LOGDEBUG : LOGERROR, "NVTEGRA: P010->NV12 scaler {}",
                      m_pSwsCtx ? "ready" : "failed");
          }

          if (m_pConvertFrame && m_pSwsCtx)
          {
            av_frame_unref(m_pConvertFrame);
            m_pConvertFrame->format = AV_PIX_FMT_NV12;
            m_pConvertFrame->width = w;
            m_pConvertFrame->height = h;

            if (av_frame_get_buffer(m_pConvertFrame, 0) >= 0 &&
                sws_scale(m_pSwsCtx, m_pTransferFrame->data, m_pTransferFrame->linesize, 0, h,
                          m_pConvertFrame->data, m_pConvertFrame->linesize) > 0)
            {
              av_frame_copy_props(m_pConvertFrame, m_pTransferFrame);
              av_frame_unref(m_pTransferFrame);
              av_frame_move_ref(m_pTransferFrame, m_pConvertFrame);
            }
            else
            {
              transferFailed = true;
            }
          }
        }
      }
      else
      {
        CLog::Log(LOGERROR, "NVTEGRA: frame transfer failed fmt={} buf={} xfer={}",
                  static_cast<int>(swFormat), bufRet, xferRet);
      }
    }

    if (transferred && !transferFailed)
    {
      m_nvtegraTransferFailures = 0;
      av_frame_unref(m_pDecodedFrame);
      av_frame_move_ref(m_pDecodedFrame, m_pTransferFrame);

      // Kodi's software decode path decides whether it needs a filter graph from
      // m_pCodecContext->pix_fmt, and CDVDVideoCodecFFmpeg::FilterOpen builds the
      // buffer source from it too. Left as AV_PIX_FMT_NVTEGRA (a hardware format
      // with no hw_frames_ctx on the ctx) every single frame tries to open a
      // hardware-format filter graph, which always fails:
      //   [src] Setting BufferSourceContext.pix_fmt to a HW format requires
      //         hw_frames_ctx to be non-NULL!
      // Measured: 511 failed opens in 31 s, then std::terminate - the retry loop
      // churns an AVFilterGraph and several MB of frame buffers per second.
      // We already hand Kodi a plain NV12 frame above, so advertise exactly that.
      // sw_pix_fmt matters too: GetPictureCommon copies it into
      // VideoPicture::pixelFormat, and it otherwise stays P010 for Main 10.
      if (m_pCodecContext->pix_fmt != AV_PIX_FMT_NV12 ||
          m_pCodecContext->sw_pix_fmt != AV_PIX_FMT_NV12)
      {
        m_pCodecContext->pix_fmt = AV_PIX_FMT_NV12;
        m_pCodecContext->sw_pix_fmt = AV_PIX_FMT_NV12;
        CLog::Log(LOGDEBUG, "NVTEGRA: codec context advertised as NV12");
      }
    }
    else
    {
      ++m_nvtegraTransferFailures;
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg: NVTEGRA frame transfer failed ({})",
                m_nvtegraTransferFailures);
      av_frame_unref(m_pDecodedFrame);
      if (m_nvtegraTransferFailures >= 5)
      {
        // Never hand an empty frame to the renderer. After repeated failures,
        // reopen the decoder; m_nvtegraFailed makes Open() skip NVDEC.
        m_nvtegraFailed = true;
        m_nvtegraHw = false;
        return VC_REOPEN;
      }
      return VC_BUFFER;
    }
  }
#endif

  if (m_decoderState == STATE_HW_FAILED && !m_pHardware)
    return VC_REOPEN;

  if(m_iLastKeyframe < m_pCodecContext->has_b_frames + 2)
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;

  if (ret == AVERROR_EOF)
  {
    // next drain hw accel or filter
    if (m_pHardware)
    {
      int flags = m_codecControlFlags;
      flags |= DVD_CODEC_CTRL_DRAIN;
      m_pHardware->SetCodecControl(flags);
      int ret = m_pHardware->Decode(m_pCodecContext, nullptr);
      if (ret == VC_PICTURE)
      {
        if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
        {
          m_hwFailedCount = 0;
          return VC_PICTURE;
        }
        else
          return VC_ERROR;
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof hw accel");
        return VC_EOF;
      }
    }
    else if (m_pFilterGraph && !m_filterEof)
    {
      int ret = FilterProcess(nullptr);
      if (ret == VC_PICTURE)
      {
        if (!SetPictureParams(pVideoPicture))
          return VC_ERROR;
        else
          return VC_PICTURE;
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof filter");
        return VC_EOF;
      }
    }
    else
    {
      m_eof = true;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof");
      return VC_EOF;
    }
  }
  else if (ret == AVERROR(EAGAIN))
  {
    return VC_BUFFER;
  }
  else if (ret)
  {
    CLog::Log(LOGERROR, "{} - avcodec_receive_frame returned failure", __FUNCTION__);
    return VC_ERROR;
  }

  // here we got a frame
  int64_t framePTS = m_pDecodedFrame->best_effort_timestamp;

  if (m_pCodecContext->skip_frame > AVDISCARD_DEFAULT)
  {
    if (m_dropCtrl.m_state == CDropControl::VALID &&
        m_dropCtrl.m_lastPTS != AV_NOPTS_VALUE &&
        framePTS != AV_NOPTS_VALUE &&
        framePTS > (m_dropCtrl.m_lastPTS + m_dropCtrl.m_diffPTS * 1.5))
    {
      m_droppedFrames++;
      if (m_interlaced)
        m_droppedFrames++;
    }
  }
  m_dropCtrl.Process(framePTS, m_pCodecContext->skip_frame > AVDISCARD_DEFAULT);

  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_KEY)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  // AV1 with keyframe-filtering=2 encodes hidden keyframes (show_frame=0) that
  // are decoded but never output. The first visible frame is INTER, not KEY.
  // The decoder only outputs frames with valid references, so trust it.
  else if (m_pCodecContext->codec_id == AV_CODEC_ID_AV1 && !m_started)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_INTERLACED)
    m_interlaced = true;
  else
    m_interlaced = false;

  if (!m_processInfo.GetVideoInterlaced() && m_interlaced)
    m_processInfo.SetVideoInterlaced(m_interlaced);

  if (!m_started)
  {
    int frames = 300;
    if (m_dropCtrl.m_state == CDropControl::VALID)
      frames = static_cast<int>(6000000 / m_dropCtrl.m_diffPTS);
    if (m_iLastKeyframe >= frames && m_pDecodedFrame->pict_type == AV_PICTURE_TYPE_I)
    {
      m_started = true;
    }
    else
    {
      av_frame_unref(m_pDecodedFrame);
      return VC_BUFFER;
    }
  }

  // push the frame to hw decoder for further processing
  if (m_pHardware)
  {
    av_frame_unref(m_pFrame);
    av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, m_pFrame);
    if (ret == VC_FLUSHED)
    {
      Reset();
      return ret;
    }
    else if (ret == VC_FATAL)
    {
      return HandleHwFatal();
    }
    else if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        return VC_PICTURE;
      }
      else
        return VC_ERROR;
    }

    return ret;
  }
  // process filters for sw decoding
  else
  {
    SetFilters();

    bool need_scale = std::ranges::find(m_formats, m_pCodecContext->pix_fmt) == m_formats.end();

    bool need_reopen = false;
    if (m_filters != m_filters_next)
      need_reopen = true;

    if (!m_filters_next.empty() && m_filterEof)
      need_reopen = true;

    if (m_pFilterIn)
    {
      if (m_pFilterIn->outputs[0]->format != m_pCodecContext->pix_fmt ||
          m_pFilterIn->outputs[0]->w != m_pCodecContext->width ||
          m_pFilterIn->outputs[0]->h != m_pCodecContext->height)
        need_reopen = true;
    }

    // try to setup new filters
    if (need_reopen || (need_scale && m_pFilterGraph == nullptr))
    {
      m_filters = m_filters_next;

      if (FilterOpen(m_filters, need_scale) < 0)
        FilterClose();
    }

    if (m_pFilterGraph && !m_filterEof)
    {
      CDVDVideoCodec::VCReturn ret = FilterProcess(m_pDecodedFrame);
      if (ret != VC_PICTURE)
        return VC_NONE;
    }
    else
    {
      av_frame_unref(m_pFrame);
      av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    }

    if (!SetPictureParams(pVideoPicture))
      return VC_ERROR;
    else
      return VC_PICTURE;
  }

  return VC_NONE;
}

bool CDVDVideoCodecFFmpeg::SetPictureParams(VideoPicture* pVideoPicture)
{
  if (!GetPictureCommon(pVideoPicture))
    return false;

  pVideoPicture->iFlags |= m_pFrame->data[0] ? 0 : DVP_FLAG_DROPPED;

  if (pVideoPicture->videoBuffer)
    pVideoPicture->videoBuffer->Release();
  pVideoPicture->videoBuffer = nullptr;

  CVideoBufferFFmpeg *buffer = dynamic_cast<CVideoBufferFFmpeg*>(m_videoBufferPool->Get());
  buffer->SetRef(m_pFrame);
  pVideoPicture->videoBuffer = buffer;

  if (m_postProc && m_processInfo.GetVideoSettings().m_PostProcess)
  {
    m_postProc->SetType(
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoPPFFmpegPostProc,
        false);
    m_postProc->Process(pVideoPicture);
  }

  return true;
}

void CDVDVideoCodecFFmpeg::Reset()
{
  m_started = false;
  m_startedInput = false;
  m_interlaced = false;
  m_decoderPts = DVD_NOPTS_VALUE;
  m_skippedDeint = 0;
  m_droppedFrames = 0;
  m_eof = false;
  m_iLastKeyframe = m_pCodecContext->has_b_frames;
  avcodec_flush_buffers(m_pCodecContext);
  av_frame_unref(m_pFrame);

  if (m_pHardware)
    m_pHardware->Reset();

  m_av1DoviRpus.clear();

  m_filters = "";
  FilterClose();
  m_dropCtrl.Reset(false);
}

void CDVDVideoCodecFFmpeg::Reopen()
{
  Dispose();
  if (!Open(m_hints, m_options))
  {
    Dispose();
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::HandleHwFatal()
{
  m_hwFailedCount++;
  CLog::Log(LOGWARNING,
            "CDVDVideoCodecFFmpeg::{} - hw decode failure {} (consecutive), retrying hardware",
            __FUNCTION__, m_hwFailedCount);
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

bool CDVDVideoCodecFFmpeg::GetPictureCommon(VideoPicture* pVideoPicture)
{
  if (!m_pFrame)
    return false;

  pVideoPicture->iWidth = m_pFrame->width;
  pVideoPicture->iHeight = m_pFrame->height;

  /* crop of 10 pixels if demuxer asked it */
  if(m_pCodecContext->coded_width  && m_pCodecContext->coded_width  < (int)pVideoPicture->iWidth
                                   && m_pCodecContext->coded_width  > (int)pVideoPicture->iWidth  - 10)
    pVideoPicture->iWidth = m_pCodecContext->coded_width;

  if(m_pCodecContext->coded_height && m_pCodecContext->coded_height < (int)pVideoPicture->iHeight
                                   && m_pCodecContext->coded_height > (int)pVideoPicture->iHeight - 10)
    pVideoPicture->iHeight = m_pCodecContext->coded_height;

  double aspect_ratio;

  /* use variable in the frame */
  AVRational pixel_aspect = m_pFrame->sample_aspect_ratio;

  if (pixel_aspect.num == 0)
    aspect_ratio = 0;
  else
    aspect_ratio = av_q2d(pixel_aspect) * pVideoPicture->iWidth / pVideoPicture->iHeight;

  if (aspect_ratio <= 0.0)
    aspect_ratio = static_cast<double>(pVideoPicture->iWidth) / pVideoPicture->iHeight;

  if (m_DAR != aspect_ratio)
  {
    m_DAR = aspect_ratio;
    m_processInfo.SetVideoDAR(static_cast<float>(m_DAR));
  }

  /* XXX: we suppose the screen has a 1.0 pixel ratio */ // CDVDVideo will compensate it.
  pVideoPicture->iDisplayHeight = pVideoPicture->iHeight;
  pVideoPicture->iDisplayWidth = static_cast<int>(RINT(pVideoPicture->iHeight * aspect_ratio));
  if (pVideoPicture->iDisplayWidth > pVideoPicture->iWidth)
  {
    pVideoPicture->iDisplayWidth  = pVideoPicture->iWidth;
    pVideoPicture->iDisplayHeight = static_cast<int>(RINT(pVideoPicture->iWidth / aspect_ratio));
  }


  pVideoPicture->pts = DVD_NOPTS_VALUE;

  AVDictionaryEntry * entry = av_dict_get(m_pFrame->metadata, "stereo_mode", NULL, 0);
  if(entry && entry->value)
  {
    pVideoPicture->stereoMode = (const char*)entry->value;
  }
  else
    pVideoPicture->stereoMode.clear();

  pVideoPicture->iRepeatPicture = 0.5 * m_pFrame->repeat_pict;
  pVideoPicture->iFlags = 0;
  pVideoPicture->iFlags |= m_pFrame->flags & AV_FRAME_FLAG_INTERLACED ? DVP_FLAG_INTERLACED : 0;
  pVideoPicture->iFlags |=
      m_pFrame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST ? DVP_FLAG_TOP_FIELD_FIRST : 0;

  if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
  {
    pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
  }

  // sw_pix_fmt is unset for a decoder that allocates its own frames, since it reaches neither
  // place libavcodec assigns it. Fall back to the frame, which is the picture actually handed to
  // the renderer, but never to a hardware surface, which describes no layout.
  pVideoPicture->pixelFormat = m_pCodecContext->sw_pix_fmt;
  if (pVideoPicture->pixelFormat == AV_PIX_FMT_NONE)
  {
    const auto frameFormat = static_cast<AVPixelFormat>(m_pFrame->format);
    const AVPixFmtDescriptor* frameDesc = av_pix_fmt_desc_get(frameFormat);
    if (frameDesc && !(frameDesc->flags & AV_PIX_FMT_FLAG_HWACCEL))
    {
      pVideoPicture->pixelFormat = frameFormat;
    }
  }

  pVideoPicture->chroma_position = m_pCodecContext->chroma_sample_location;
  pVideoPicture->color_primaries = m_pCodecContext->color_primaries == AVCOL_PRI_UNSPECIFIED ? m_hints.colorPrimaries : m_pCodecContext->color_primaries;
  pVideoPicture->m_originalColorPrimaries = pVideoPicture->color_primaries;
  pVideoPicture->color_transfer = m_pCodecContext->color_trc == AVCOL_TRC_UNSPECIFIED ? m_hints.colorTransferCharacteristic : m_pCodecContext->color_trc;
  pVideoPicture->color_space = m_pCodecContext->colorspace == AVCOL_SPC_UNSPECIFIED ? m_hints.colorSpace : m_pCodecContext->colorspace;
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pVideoPicture->pixelFormat);
  pVideoPicture->colorBits = desc ? desc->comp[0].depth : 8;

  AVColorRange range = m_hints.colorRange;
  if (m_pCodecContext->color_range == AVCOL_RANGE_JPEG ||
    m_pCodecContext->pix_fmt == AV_PIX_FMT_YUVJ420P)
    range = AVCOL_RANGE_JPEG;
  else if (range == AVCOL_RANGE_UNSPECIFIED)
    range = m_pCodecContext->color_range;

  pVideoPicture->color_range = VideoPicture::IsFullRange(range, pVideoPicture->pixelFormat);

  //! @todo: ffmpeg doesn't seem like they know how they want to handle this.
  // av_frame_get_qp_table is deprecated but there doesn't seem to be a valid
  // replacement. the following is basically what av_frame_get_qp_table does
  // internally so we can avoid the deprecation warning however it may still
  // break in the future because some definitions are guarded and may be removed.

  pVideoPicture->qp_table = nullptr;
  pVideoPicture->qstride = 0;
  pVideoPicture->qscale_type = 0;

  pVideoPicture->hdrType = m_hints.hdrType;

#if defined(TARGET_DARWIN_TVOS)
  // Adaptive manifests may omit HDR signaling even when the decoded HEVC
  // picture identifies an HDR10/HLG base layer. A Dolby Vision fallback is
  // valid only when its profile and compatibility ID say so explicitly.
  if ((pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE ||
       pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION) &&
      pVideoPicture->color_primaries == AVCOL_PRI_BT2020)
  {
    const bool noDolbyVision =
        pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE && m_hints.dovi.dv_profile == 0;
    if (pVideoPicture->color_transfer == AVCOL_TRC_SMPTE2084 &&
        (noDolbyVision || m_hints.HasHDR10DolbyVisionBaseLayer()))
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
    else if (pVideoPicture->color_transfer == AVCOL_TRC_ARIB_STD_B67 &&
             (noDolbyVision || m_hints.HasHLGDolbyVisionBaseLayer()))
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HLG;
  }
#endif

  AVFrameSideData* sd;

  // https://github.com/FFmpeg/FFmpeg/blob/991d417692/doc/APIchanges#L18-L20
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_VIDEO_ENC_PARAMS);
  if (sd)
  {
    unsigned int mb_h = (m_pFrame->height + 15) / 16;
    unsigned int mb_w = (m_pFrame->width + 15) / 16;
    unsigned int nb_mb = mb_h * mb_w;
    unsigned int block_idx;

    auto par = reinterpret_cast<AVVideoEncParams*>(sd->data);
    if (par->type == AV_VIDEO_ENC_PARAMS_MPEG2 && (par->nb_blocks == 0 || par->nb_blocks == nb_mb))
    {
      pVideoPicture->qstride = mb_w;
      pVideoPicture->qscale_type = par->type;
      pVideoPicture->qp_table = static_cast<int8_t*>(av_malloc(nb_mb));
      for (block_idx = 0; block_idx < nb_mb; block_idx++)
      {
        AVVideoBlockParams* b = av_video_enc_params_block(par, block_idx);
        pVideoPicture->qp_table[block_idx] = par->qp + b->delta_qp;
      }
    }
  }

  pVideoPicture->pict_type = m_pFrame->pict_type;

  // metadata
  pVideoPicture->hasDisplayMetadata = false;
  pVideoPicture->hasLightMetadata = false;
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
  if (sd)
  {
    pVideoPicture->displayMetadata = *(AVMasteringDisplayMetadata *)sd->data;
    pVideoPicture->hasDisplayMetadata = true;
  }
  else if (m_hints.masteringMetadata)
  {
    pVideoPicture->displayMetadata = *m_hints.masteringMetadata.get();
    pVideoPicture->hasDisplayMetadata = true;
  }
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
  if (sd)
  {
    pVideoPicture->lightMetadata = *(AVContentLightMetadata *)sd->data;
    pVideoPicture->hasLightMetadata = true;
  }
  else if (m_hints.contentLightMetadata)
  {
    pVideoPicture->lightMetadata = *m_hints.contentLightMetadata.get();
    pVideoPicture->hasLightMetadata = true;
  }

  pVideoPicture->doviRpu.reset();
  if (m_exportDoviRpu)
  {
    std::vector<uint8_t> rpu;
    if (m_hints.codec == AV_CODEC_ID_AV1)
    {
      const auto it = m_av1DoviRpus.find(m_pFrame->pts);
      if (it != m_av1DoviRpus.end())
      {
        rpu = std::move(it->second);
        m_av1DoviRpus.erase(m_av1DoviRpus.begin(), std::next(it));
      }
    }
    else
    {
      sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
      if (sd && sd->size > 0)
        rpu = KODI::UTILS::DOLBYVISION::HevcRpuToNal(sd->data, sd->size);
    }

    if (!rpu.empty())
      pVideoPicture->doviRpu = std::make_shared<DoviRpu>(DoviRpu{
          m_hints.dovi.dv_profile, m_hints.dovi.dv_bl_signal_compatibility_id, std::move(rpu)});
  }

  if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_METADATA);
    if (sd)
    {
      AVDOVIMetadata* dovi = (AVDOVIMetadata*)sd->data;
      const AVDOVIRpuDataHeader* hdr = av_dovi_get_header(dovi);
      const AVDOVIDataMapping* mapping = av_dovi_get_mapping(dovi);

      if (hdr != nullptr && hdr->el_spatial_resampling_filter_flag == 1 &&
          hdr->disable_residual_flag == 0)
      {
        pVideoPicture->strDVELType = "MEL";
        for (int i = 0; i < 3; i++)
        {
          if (mapping != nullptr &&
              (mapping->nlq[i].nlq_offset != 0 || mapping->nlq[i].vdr_in_max != 8388608 ||
               mapping->nlq[i].linear_deadzone_slope != 0 ||
               mapping->nlq[i].linear_deadzone_threshold != 0))
          {
            pVideoPicture->strDVELType = "FEL";
            break;
          }
        }
      }
    }
  }

  if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
      pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
    if (sd)
    {
      if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10)
        pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
      else
        pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
    }
  }

  if (pVideoPicture->iRepeatPicture)
    pVideoPicture->dts = DVD_NOPTS_VALUE;
  else
    pVideoPicture->dts = m_dts;

  m_dts = DVD_NOPTS_VALUE;

  int64_t bpts = m_pFrame->best_effort_timestamp;
  if (bpts != AV_NOPTS_VALUE)
  {
    pVideoPicture->pts = (double)bpts * DVD_TIME_BASE / AV_TIME_BASE;
    if (pVideoPicture->pts == m_decoderPts)
    {
      pVideoPicture->iRepeatPicture = -0.5;
      pVideoPicture->pts = DVD_NOPTS_VALUE;
      pVideoPicture->dts = DVD_NOPTS_VALUE;
    }
  }
  else
    pVideoPicture->pts = DVD_NOPTS_VALUE;

  if (pVideoPicture->pts != DVD_NOPTS_VALUE)
    m_decoderPts = pVideoPicture->pts;

  if (m_requestSkipDeint)
  {
    pVideoPicture->iFlags |= DVD_CODEC_CTRL_SKIPDEINT;
    m_skippedDeint++;
  }

  m_requestSkipDeint = false;
  pVideoPicture->iFlags |= m_codecControlFlags;

  if (pVideoPicture->color_primaries == AVCOL_PRI_UNSPECIFIED)
  {
    if (pVideoPicture->iDisplayWidth > 1024 || pVideoPicture->iDisplayHeight >= 600)
      pVideoPicture->color_primaries = AVCOL_PRI_BT709;
    else
      pVideoPicture->color_primaries = AVCOL_PRI_BT470BG;
  }

  return true;
}

int CDVDVideoCodecFFmpeg::FilterOpen(const std::string& filters, bool scale)
{
  int result;

  if (m_pFilterGraph)
    FilterClose();

  if (filters.empty() && !scale)
    return 0;

  if (m_pHardware)
  {
    CLog::Log(LOGWARNING, "CDVDVideoCodecFFmpeg::FilterOpen - skipped opening filters on hardware decode");
    return 0;
  }

  if (!((m_pFilterGraph = avfilter_graph_alloc())))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - unable to alloc filter graph");
    return -1;
  }

  if (m_decoderState == STATE_SW_SINGLE)
    m_pFilterGraph->nb_threads = 1;

  const AVFilter* srcFilter = avfilter_get_by_name("buffer");
  const AVFilter* outFilter = avfilter_get_by_name("buffersink"); // should be last filter in the graph for now

  std::string args = StringUtils::Format(
      "video_size={}x{}:pix_fmt={}:time_base={}/{}:pixel_aspect={}/{}", m_pCodecContext->width,
      m_pCodecContext->height, m_pCodecContext->pix_fmt,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.num : 1,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.den : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.num : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.den : 1);

  if (!((m_pFilterOut = avfilter_graph_alloc_filter(m_pFilterGraph, outFilter, "out"))))
  {
    CLog::LogF(LOGERROR, "unable to alloc filter out");
    return -1;
  }

#if LIBAVFILTER_BUILD >= AV_VERSION_INT(10, 6, 100)
  if ((result = av_opt_set_array(m_pFilterOut, "pixel_formats", AV_OPT_SEARCH_CHILDREN, 0,
                                 m_formats.size(), AV_OPT_TYPE_PIXEL_FMT, m_formats.data())) < 0)
#else
  if ((result = av_opt_set_int_list(m_pFilterOut, "pix_fmts", m_formats.data(), AV_PIX_FMT_NONE,
                                    AV_OPT_SEARCH_CHILDREN)) < 0)
#endif
  {
    CLog::LogF(LOGERROR, "failed setting pix formats");
    return result;
  }

  if ((result = avfilter_init_str(m_pFilterOut, nullptr) < 0))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_init_str: out");
    avfilter_free(m_pFilterOut);
    return result;
  }

  if ((result = avfilter_graph_create_filter(&m_pFilterIn, srcFilter, "src", args.c_str(), NULL,
                                             m_pFilterGraph)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_create_filter: src");
    return result;
  }

  if (!filters.empty())
  {
    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs  = avfilter_inout_alloc();

    outputs->name = av_strdup("in");
    outputs->filter_ctx = m_pFilterIn;
    outputs->pad_idx = 0;
    outputs->next = nullptr;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = m_pFilterOut;
    inputs->pad_idx = 0;
    inputs->next = nullptr;

    result = avfilter_graph_parse_ptr(m_pFilterGraph, m_filters.c_str(), &inputs, &outputs, NULL);
    avfilter_inout_free(&outputs);
    avfilter_inout_free(&inputs);

    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_parse");
      return result;
    }

    if (filters.compare(0,5,"bwdif") == 0)
    {
      m_processInfo.SetVideoDeintMethod(filters);
    }
    else
    {
      m_processInfo.SetVideoDeintMethod("none");
    }
  }
  else
  {
    if ((result = avfilter_link(m_pFilterIn, 0, m_pFilterOut, 0)) < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_link");
      return result;
    }

    m_processInfo.SetVideoDeintMethod("none");
  }

  if ((result = avfilter_graph_config(m_pFilterGraph,  nullptr)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_config");
    return result;
  }

  if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
  {
    char* graphDump = avfilter_graph_dump(m_pFilterGraph, nullptr);
    if (graphDump)
    {
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::FilterOpen - Final filter graph:\n{}", graphDump);
      av_freep(&graphDump);
    }
  }

  m_filterEof = false;
  return result;
}

void CDVDVideoCodecFFmpeg::FilterClose()
{
  if (m_pFilterGraph)
  {
    CLog::Log(LOGDEBUG, LOGVIDEO, "CDVDVideoCodecFFmpeg::FilterClose - Freeing filter graph");
    avfilter_graph_free(&m_pFilterGraph);

    // Disposed by above code
    m_pFilterIn = nullptr;
    m_pFilterOut = nullptr;
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::FilterProcess(AVFrame* frame)
{
  int result;

  if (frame || (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN))
  {
    result = av_buffersrc_add_frame(m_pFilterIn, frame);
    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersrc_add_frame");
      return VC_ERROR;
    }
  }

  result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);

  if (result  == AVERROR(EAGAIN))
    return VC_BUFFER;
  else if (result == AVERROR_EOF)
  {
    result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);
    m_filterEof = true;
    if (result < 0)
      return VC_BUFFER;
  }
  else if (result < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersink_get_frame");
    return VC_ERROR;
  }

  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, m_pFilterFrame);

  return VC_PICTURE;
}

unsigned CDVDVideoCodecFFmpeg::GetConvergeCount()
{
  return m_iLastKeyframe;
}

unsigned CDVDVideoCodecFFmpeg::GetAllowedReferences()
{
  if(m_pHardware)
    return m_pHardware->GetAllowedReferences();
  else
    return 0;
}

bool CDVDVideoCodecFFmpeg::GetCodecStats(double &pts, int &droppedFrames, int &skippedPics)
{
  if (m_decoderPts != DVD_NOPTS_VALUE)
    pts = m_decoderPts;
  else
    pts = m_dts;

  if (m_droppedFrames)
    droppedFrames = m_droppedFrames;
  else
    droppedFrames = -1;
  m_droppedFrames = 0;

  if (m_skippedDeint)
    skippedPics = m_skippedDeint;
  else
    skippedPics = -1;
  m_skippedDeint = 0;

  return true;
}

void CDVDVideoCodecFFmpeg::SetCodecControl(int flags)
{
  m_codecControlFlags = flags;

  if (m_pCodecContext)
  {
    bool bDrop = (flags & DVD_CODEC_CTRL_DROP_ANY) != 0;
    if (bDrop && m_pHardware && m_pHardware->CanSkipDeint())
    {
      m_requestSkipDeint = true;
      bDrop = false;
    }
    else
      m_requestSkipDeint = false;

    if (bDrop)
    {
      m_pCodecContext->skip_frame = AVDISCARD_NONREF;
      m_pCodecContext->skip_idct = AVDISCARD_NONREF;
      m_pCodecContext->skip_loop_filter = AVDISCARD_NONREF;
    }
    else
    {
      m_pCodecContext->skip_frame = m_keyframesOnly ? AVDISCARD_NONKEY : AVDISCARD_DEFAULT;
      m_pCodecContext->skip_idct = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_loop_filter = m_keyframesOnly ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
    }
  }

  if (m_pHardware)
    m_pHardware->SetCodecControl(flags);
}

void CDVDVideoCodecFFmpeg::SetHardware(IHardwareDecoder* hardware)
{
  if (m_pHardware)
    m_pHardware->Release();
  m_pHardware = hardware;
  UpdateName();
}

IHardwareDecoder* CDVDVideoCodecFFmpeg::GetHWAccel()
{
  return m_pHardware;
}

