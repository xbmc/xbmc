/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// http://developer.android.com/reference/android/media/MediaCodec.html
//
// Android MediaCodec class can be used to access low-level media codec,
// i.e. encoder/decoder components. (android.media.MediaCodec). Requires SDK21+
//

#include "DVDVideoCodecAndroidMediaCodec.h"

#include "DVDClock.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/Interface/DemuxCrypto.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "media/decoderfilter/DecoderFilterManager.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/BitStream/BitstreamConverter.h"
#include "utils/CPUInfo.h"
#include "utils/StringUtils.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/android/AndroidUtils.h"
#include "windowing/android/WinSystemAndroidGLESContext.h"

#include "platform/android/activity/AndroidTunnel.h"
#include "platform/android/activity/JNIXBMCSurfaceTextureOnFrameAvailableListener.h"
#include "platform/android/activity/XBMCApp.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <androidjni/AudioManager.h>
#include <androidjni/ByteBuffer.h>
#include <androidjni/Context.h>
#include <androidjni/MediaCodec.h>
#include <androidjni/MediaCodecCodecException.h>
#include <androidjni/MediaCodecCryptoInfo.h>
#include <androidjni/MediaCodecInfo.h>
#include <androidjni/MediaCodecList.h>
#include <androidjni/MediaCrypto.h>
#include <androidjni/PackageManager.h>
#include <androidjni/Surface.h>
#include <androidjni/SurfaceTexture.h>
#include <androidjni/UUID.h>

#include <EGL/egl.h>

extern "C"
{
#include <libavcodec/bsf.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/opt.h>
}

using namespace KODI::MESSAGING;

enum MEDIACODEC_STATES
{
  MEDIACODEC_STATE_UNINITIALIZED,
  MEDIACODEC_STATE_CONFIGURED,
  MEDIACODEC_STATE_FLUSHED,
  MEDIACODEC_STATE_RUNNING,
  MEDIACODEC_STATE_WAIT_ENDOFSTREAM,
  MEDIACODEC_STATE_ENDOFSTREAM,
  MEDIACODEC_STATE_ERROR,
  MEDIACODEC_STATE_STOPPED
};

/*****************************************************************************/
namespace
{
struct PendingTextureDeletes
{
  std::mutex mutex;
  std::vector<GLuint> textures;
  bool callbackPosted{false};
};

PendingTextureDeletes& GetPendingTextureDeletes()
{
  static PendingTextureDeletes pending;
  return pending;
}

void CallbackDeleteTextures(void*)
{
  auto& pending = GetPendingTextureDeletes();
  std::vector<GLuint> textures;
  {
    std::lock_guard lock(pending.mutex);
    pending.callbackPosted = false;
    if (eglGetCurrentContext() == EGL_NO_CONTEXT)
      return;
    textures.swap(pending.textures);
  }
  if (!textures.empty())
    glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
}
} // namespace

CMediaCodecSurfaceTexture::CMediaCodecSurfaceTexture(
    unsigned int textureId, std::shared_ptr<CJNISurfaceTexture> surfaceTexture)
  : m_textureId(textureId),
    m_surfaceTexture(std::move(surfaceTexture))
{
}

CMediaCodecSurfaceTexture::~CMediaCodecSurfaceTexture()
{
  if (m_surfaceTexture)
  {
    m_surfaceTexture->release();
    xbmc_jnienv()->ExceptionClear();
    m_surfaceTexture.reset();
  }

  if (m_textureId > 0)
  {
    const GLuint textureId = std::exchange(m_textureId, 0);
    const auto messenger = CServiceBroker::GetAppMessenger();
    if (messenger && messenger->IsProcessThread() && eglGetCurrentContext() != EGL_NO_CONTEXT)
    {
      FlushPendingDeletes();
      glDeleteTextures(1, &textureId);
    }
    else
    {
      static ThreadMessageCallback callback{&CallbackDeleteTextures, nullptr};
      auto& pending = GetPendingTextureDeletes();
      bool postCallback = false;
      {
        std::lock_guard lock(pending.mutex);
        pending.textures.push_back(textureId);
        if (messenger && !pending.callbackPosted)
        {
          pending.callbackPosted = true;
          postCallback = true;
        }
      }
      if (postCallback)
        messenger->PostMsg(TMSG_CALLBACK, -1, -1, &callback);
    }
  }
}

void CMediaCodecSurfaceTexture::FlushPendingDeletes()
{
  if (eglGetCurrentContext() == EGL_NO_CONTEXT)
    return;

  auto& pending = GetPendingTextureDeletes();
  std::vector<GLuint> textures;
  {
    std::lock_guard lock(pending.mutex);
    textures.swap(pending.textures);
  }
  if (!textures.empty())
    glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
}

/*****************************************************************************/
class CDVDMediaCodecOnFrameAvailable : public CEvent,
                                       public jni::CJNIXBMCSurfaceTextureOnFrameAvailableListener
{
public:
  explicit CDVDMediaCodecOnFrameAvailable(std::shared_ptr<CMediaCodecSurfaceTexture> surfaceTexture)
    : CJNIXBMCSurfaceTextureOnFrameAvailableListener(),
      m_surfaceTexture(std::move(surfaceTexture))
  {
    m_surfaceTexture->GetSurfaceTexture().setOnFrameAvailableListener(*this);
  }

  ~CDVDMediaCodecOnFrameAvailable() override
  {
    // unhook the callback
    CJNIXBMCSurfaceTextureOnFrameAvailableListener nullListener(jni::jhobject(NULL));
    m_surfaceTexture->GetSurfaceTexture().setOnFrameAvailableListener(nullListener);
  }

protected:
  void onFrameAvailable() override { Set(); }

private:
  std::shared_ptr<CMediaCodecSurfaceTexture> m_surfaceTexture;
};

/*****************************************************************************/
/*****************************************************************************/
void CMediaCodecVideoBuffer::Set(int bufferId,
                                 std::shared_ptr<CMediaCodecSurfaceTexture> surfacetexture,
                                 std::shared_ptr<CDVDMediaCodecOnFrameAvailable> frameready,
                                 std::shared_ptr<jni::CJNIXBMCVideoView> videoview)
{
  m_bufferId = bufferId;
  m_surfacetexture = std::move(surfacetexture);
  m_frameready = std::move(frameready);
  m_videoview = std::move(videoview);
}

void CMediaCodecVideoBuffer::Reset(std::shared_ptr<CMediaCodecSurfaceTexture>& surfaceTexture,
                                   std::shared_ptr<CDVDMediaCodecOnFrameAvailable>& frameAvailable,
                                   std::shared_ptr<jni::CJNIXBMCVideoView>& videoView)
{
  surfaceTexture = std::move(m_surfacetexture);
  frameAvailable = std::move(m_frameready);
  videoView = std::move(m_videoview);
}

bool CMediaCodecVideoBuffer::WaitForFrame(int millis)
{
  return m_frameready->Wait(std::chrono::milliseconds(millis));
}

void CMediaCodecVideoBuffer::ReleaseOutputBuffer(bool render, int64_t displayTime, CMediaCodecVideoBufferPool* pool)
{
  auto* bufferPool{static_cast<CMediaCodecVideoBufferPool*>(pool ? pool : m_pool.get())};
  std::unique_lock lock(bufferPool->GetCriticalSection());

  std::shared_ptr<CJNIMediaCodec> codec(bufferPool->GetMediaCodec());

  if (m_bufferId < 0 || !codec)
    return;

  // release OutputBuffer and render if indicated
  // then wait for rendered frame to become available.

  if (render)
    if (m_frameready)
      m_frameready->Reset();

  if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
  {
    int64_t diff = displayTime ? displayTime - CurrentHostCounter() : 0;
    CLog::Log(
        LOGDEBUG,
        "CMediaCodecVideoBuffer::ReleaseOutputBuffer index({}), render({}), time:{}, offset:{}",
        m_bufferId, render, displayTime, diff);
  }

  if (!render || displayTime == 0)
    codec->releaseOutputBuffer(m_bufferId, render);
  else
    codec->releaseOutputBufferAtTime(m_bufferId, displayTime);
  m_bufferId = -1; //mark released

  if (xbmc_jnienv()->ExceptionCheck())
  {
    CLog::Log(LOGERROR, "CMediaCodecVideoBuffer::ReleaseOutputBuffer error in render({})", render);
    xbmc_jnienv()->ExceptionDescribe();
    xbmc_jnienv()->ExceptionClear();
  }
}

int CMediaCodecVideoBuffer::GetBufferId() const
{
  // since m_texture never changes,
  // we do not need a m_section lock here.
  return m_bufferId;
}

int CMediaCodecVideoBuffer::GetTextureId() const
{
  return m_surfacetexture ? static_cast<int>(m_surfacetexture->GetTextureId()) : 0;
}

void CMediaCodecVideoBuffer::GetTransformMatrix(float *textureMatrix)
{
  m_surfacetexture->GetSurfaceTexture().getTransformMatrix(textureMatrix);
}

void CMediaCodecVideoBuffer::UpdateTexImage()
{
  // updateTexImage will check and spew any prior gl errors,
  // clear them before we call updateTexImage.
  glGetError();

  // this is key, after calling releaseOutputBuffer, we must
  // wait a little for MediaCodec to render to the surface.
  // Then we can updateTexImage without delay. If we do not
  // wait, then video playback gets jerky. To optimize this,
  // we hook the SurfaceTexture OnFrameAvailable callback
  // using CJNISurfaceTextureOnFrameAvailableListener and wait
  // on a CEvent to fire. 50ms seems to be a good max fallback.
  WaitForFrame(50);

  m_surfacetexture->GetSurfaceTexture().updateTexImage();
  if (xbmc_jnienv()->ExceptionCheck())
  {
    CLog::Log(LOGERROR, "CMediaCodecVideoBuffer::UpdateTexImage updateTexImage:ExceptionCheck");
    xbmc_jnienv()->ExceptionDescribe();
    xbmc_jnienv()->ExceptionClear();
  }
}

void CMediaCodecVideoBuffer::RenderUpdate(const CRect &DestRect, int64_t displayTime)
{
  CRect surfRect = m_videoview->getSurfaceRect();
  if (DestRect != surfRect)
  {
    CRect adjRect = CXBMCApp::Get().MapRenderToDroid(DestRect);
    if (adjRect != surfRect)
    {
      m_videoview->setSurfaceRect(adjRect);
      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CMediaCodecVideoBuffer::RenderUpdate: Dest - {:f}+{:f}-{:f}x{:f}", DestRect.x1,
                DestRect.y1, DestRect.Width(), DestRect.Height());
      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CMediaCodecVideoBuffer::RenderUpdate: Adj  - {:f}+{:f}-{:f}x{:f}", adjRect.x1,
                adjRect.y1, adjRect.Width(), adjRect.Height());

      // setVideoViewSurfaceRect is async, so skip rendering this frame
      ReleaseOutputBuffer(false, 0);
    }
    else
      ReleaseOutputBuffer(true, displayTime);
  }
  else
    ReleaseOutputBuffer(true, displayTime);
}

/*****************************************************************************/
/*****************************************************************************/
CMediaCodecVideoBufferPool::~CMediaCodecVideoBufferPool()
{
  CLog::Log(LOGDEBUG,
            "CMediaCodecVideoBufferPool::~CMediaCodecVideoBufferPool Releasing {} buffers",
            static_cast<unsigned int>(m_videoBuffers.size()));
  for (auto buffer : m_videoBuffers)
    delete buffer;
}

CVideoBuffer* CMediaCodecVideoBufferPool::Get()
{
  std::unique_lock lock(m_criticalSection);

  if (m_freeBuffers.empty())
  {
    m_freeBuffers.push_back(m_videoBuffers.size());
    m_videoBuffers.push_back(new CMediaCodecVideoBuffer(static_cast<int>(m_videoBuffers.size())));
  }
  int bufferIdx(m_freeBuffers.back());
  m_freeBuffers.pop_back();

  m_videoBuffers[bufferIdx]->Acquire(shared_from_this());

  return m_videoBuffers[bufferIdx];
}

void CMediaCodecVideoBufferPool::Return(int id)
{
  std::shared_ptr<CMediaCodecSurfaceTexture> surfaceTexture;
  std::shared_ptr<CDVDMediaCodecOnFrameAvailable> frameReady;
  std::shared_ptr<jni::CJNIXBMCVideoView> videoView;
  {
    std::unique_lock lock(m_criticalSection);
    m_videoBuffers[id]->ReleaseOutputBuffer(false, 0, this);
    m_videoBuffers[id]->Reset(surfaceTexture, frameReady, videoView);
    m_freeBuffers.push_back(id);
  }
}

std::shared_ptr<CJNIMediaCodec> CMediaCodecVideoBufferPool::GetMediaCodec()
{
  std::unique_lock lock(m_criticalSection);
  return m_codec;
}

void CMediaCodecVideoBufferPool::ResetMediaCodec()
{
  ReleaseMediaCodecBuffers();

  std::unique_lock lock(m_criticalSection);
  m_codec = nullptr;
}

void CMediaCodecVideoBufferPool::ReleaseMediaCodecBuffers()
{
  std::unique_lock lock(m_criticalSection);
  for (auto buffer : m_videoBuffers)
    buffer->ReleaseOutputBuffer(false, 0, this);
}

void CMediaCodecVideoBufferPool::InvalidateMediaCodecBuffers()
{
  std::unique_lock lock(m_criticalSection);
  for (auto buffer : m_videoBuffers)
    buffer->InvalidateOutputBuffer();
}

/*****************************************************************************/
/*****************************************************************************/
CDVDVideoCodecAndroidMediaCodec::CDVDVideoCodecAndroidMediaCodec(CProcessInfo& processInfo,
                                                                 bool surface_render)
  : CDVDVideoCodec(processInfo),
    m_formatname("mediacodec"),
    m_jnivideoview(nullptr),
    m_bitstream(nullptr),
    m_render_surface(surface_render)
{
  m_videobuffer.Reset();
}

CDVDVideoCodecAndroidMediaCodec::~CDVDVideoCodecAndroidMediaCodec()
{
  Dispose();

  if (m_crypto)
  {
    delete m_crypto;
    m_crypto = nullptr;
  }
  if (m_mpeg2_sequence)
  {
    delete (m_mpeg2_sequence);
    m_mpeg2_sequence = nullptr;
  }
}

std::unique_ptr<CDVDVideoCodec> CDVDVideoCodecAndroidMediaCodec::Create(CProcessInfo& processInfo)
{
  return std::make_unique<CDVDVideoCodecAndroidMediaCodec>(processInfo);
}

bool CDVDVideoCodecAndroidMediaCodec::Register()
{
  CDVDFactoryCodec::RegisterHWVideoCodec("mediacodec_dec", &CDVDVideoCodecAndroidMediaCodec::Create);
  return true;
}

std::atomic<bool> CDVDVideoCodecAndroidMediaCodec::m_InstanceGuard(false);

bool CDVDVideoCodecAndroidMediaCodec::Open(CDVDStreamInfo &hints, CDVDCodecOptions &options)
{
  std::vector<CJNIMediaCodecInfo> codecInfos;
  int profile(0);
  CJNIUUID uuid(0, 0);

  // allow only 1 instance here
  if (m_InstanceGuard.exchange(true))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open - InstanceGuard locked");
    return false;
  }
  m_opened = false;
  m_needSecureDecoder = false;
  m_openHints = hints;
  m_openOptions = options;
  m_tunnelSupported = false;
  m_tunneled = false;

  // mediacodec crashes with null size. Trap this...
  if (!hints.width || !hints.height)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open - {}", "null size, cannot handle");
    goto FAIL;
  }
  else if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
               CSettings::SETTING_VIDEOPLAYER_USEMEDIACODEC) &&
           !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
               CSettings::SETTING_VIDEOPLAYER_USEMEDIACODECSURFACE))
    goto FAIL;

  CLog::Log(
      LOGDEBUG,
      "CDVDVideoCodecAndroidMediaCodec::Open hints: Width {} x Height {}, Fpsrate {} / Fpsscale "
      "{}, CodecID {}, Level {}, Profile {}, PTS_invalid {}, Tag {}, Extradata-Size: {}",
      hints.width, hints.height, hints.fpsrate, hints.fpsscale, hints.codec, hints.level,
      hints.profile, hints.ptsinvalid, hints.codec_tag, hints.extradata.GetSize());

  m_render_surface = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOPLAYER_USEMEDIACODECSURFACE);

  // Many TVs ignore the rotation that MediaCodec applies to the video surface.
  // Without the surface, the renderer rotates the picture itself.
  // Encrypted streams keep the surface, as secure decoders can only output to one.
  if (m_render_surface && hints.orientation != 0 && !hints.cryptoSession &&
      CXBMCApp::Get().GetPackageManager().hasSystemFeature(CJNIPackageManager::FEATURE_LEANBACK))
  {
    CLog::LogF(LOGINFO, "Video is rotated by {} degrees, not using MediaCodec (Surface)",
               hints.orientation);
    m_render_surface = false;
  }

  m_state = MEDIACODEC_STATE_UNINITIALIZED;
  m_codecControlFlags = 0;
  m_hints = hints;
  m_dtsShift = DVD_NOPTS_VALUE;
  m_useDTSforPTS = false;

  switch(m_hints.codec)
  {
    case AV_CODEC_ID_MPEG2VIDEO:
      m_mime = "video/mpeg2";
      m_mpeg2_sequence = new mpeg2_sequence;
      m_mpeg2_sequence->width  = m_hints.width;
      m_mpeg2_sequence->height = m_hints.height;
      m_mpeg2_sequence->ratio  = m_hints.aspect;
      m_mpeg2_sequence->fps_scale = m_hints.fpsscale;
      m_mpeg2_sequence->fps_rate = m_hints.fpsrate;
      m_useDTSforPTS = true;
      m_formatname = "amc-mpeg2";
      break;
    case AV_CODEC_ID_MPEG4:
      m_mime = "video/mp4v-es";
      m_formatname = "amc-mpeg4";
      m_useDTSforPTS = true;
      break;
    case AV_CODEC_ID_H263:
      m_mime = "video/3gpp";
      m_formatname = "amc-h263";
      break;
    case AV_CODEC_ID_VP6:
    case AV_CODEC_ID_VP6F:
      m_mime = "video/x-vnd.on2.vp6";
      m_formatname = "amc-vp6";
      break;
    case AV_CODEC_ID_VP8:
      m_mime = "video/x-vnd.on2.vp8";
      m_formatname = "amc-vp8";
      break;
    case AV_CODEC_ID_VP9:
      switch (m_hints.profile)
      {
        case AV_PROFILE_VP9_0:
          profile = CJNIMediaCodecInfoCodecProfileLevel::VP9Profile0;
          break;
        case AV_PROFILE_VP9_1:
          profile = CJNIMediaCodecInfoCodecProfileLevel::VP9Profile1;
          break;
        case AV_PROFILE_VP9_2:
          profile = CJNIMediaCodecInfoCodecProfileLevel::VP9Profile2;
          break;
        case AV_PROFILE_VP9_3:
          profile = CJNIMediaCodecInfoCodecProfileLevel::VP9Profile3;
          break;
        default:;
      }
      m_mime = "video/x-vnd.on2.vp9";
      m_formatname = "amc-vp9";
      m_hints.extradata = {};
      break;
    case AV_CODEC_ID_AVS:
    case AV_CODEC_ID_CAVS:
    case AV_CODEC_ID_H264:
      switch (m_hints.profile)
      {
        case AV_PROFILE_H264_BASELINE:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileBaseline;
          break;
        case AV_PROFILE_H264_MAIN:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileMain;
          break;
        case AV_PROFILE_H264_EXTENDED:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileExtended;
          break;
        case AV_PROFILE_H264_HIGH:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileHigh;
          break;
        case AV_PROFILE_H264_HIGH_10:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileHigh10;
          break;
        case AV_PROFILE_H264_HIGH_422:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileHigh422;
          break;
        case AV_PROFILE_H264_HIGH_444:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AVCProfileHigh444;
          break;
        // All currently not supported formats
        case AV_PROFILE_H264_HIGH_10_INTRA:
        case AV_PROFILE_H264_HIGH_422_INTRA:
        case AV_PROFILE_H264_HIGH_444_PREDICTIVE:
        case AV_PROFILE_H264_HIGH_444_INTRA:
        case AV_PROFILE_H264_CAVLC_444:
          goto FAIL;
        default:
          break;
      }
      m_mime = "video/avc";
      m_formatname = "amc-h264";
      // check for h264-avcC and convert to h264-annex-b
      if (m_hints.extradata && !m_hints.cryptoSession)
      {
        m_bitstream = std::make_unique<CBitstreamConverter>();
        if (!m_bitstream->Open(m_hints.codec, m_hints.extradata.GetData(),
                               m_hints.extradata.GetSize()))
        {
          m_bitstream.reset();
        }
      }
      break;
    case AV_CODEC_ID_HEVC:
    {
      switch (m_hints.profile)
      {
        case AV_PROFILE_HEVC_MAIN:
          profile = CJNIMediaCodecInfoCodecProfileLevel::HEVCProfileMain;
          break;
        case AV_PROFILE_HEVC_MAIN_10:
          profile = CJNIMediaCodecInfoCodecProfileLevel::HEVCProfileMain10;
          break;
        case AV_PROFILE_HEVC_MAIN_STILL_PICTURE:
          profile = CJNIMediaCodecInfoCodecProfileLevel::HEVCProfileMainStill;
          break;
        case AV_PROFILE_HEVC_REXT:
          // No known h/w decoder supporting Hi10P
          goto FAIL;
        default:
          break;
      }

      m_mime = "video/hevc";
      m_formatname = "amc-hevc";

      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      bool convertDovi{false};
      bool removeDovi{false};
      bool removeHdr10Plus{false};
      bool doviZeroLevel5{false};

      if (settings)
      {
        convertDovi = settings->GetBool(CSettings::SETTING_VIDEOPLAYER_CONVERTDOVI);
        doviZeroLevel5 = settings->GetBool(CSettings::SETTING_VIDEOPLAYER_DOVIZEROLEVEL5);

        const std::shared_ptr<CSettingList> allowedHdrFormatsSetting(
            std::dynamic_pointer_cast<CSettingList>(
                settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_ALLOWEDHDRFORMATS)));
        removeDovi = !CSettingUtils::FindIntInList(
            allowedHdrFormatsSetting, CSettings::VIDEOPLAYER_ALLOWED_HDR_TYPE_DOLBY_VISION);
        removeHdr10Plus = !CSettingUtils::FindIntInList(
            allowedHdrFormatsSetting, CSettings::VIDEOPLAYER_ALLOWED_HDR_TYPE_HDR10PLUS);
      }

      bool isDvhe = (m_hints.codec_tag == MKTAG('d', 'v', 'h', 'e'));
      bool isDvh1 = (m_hints.codec_tag == MKTAG('d', 'v', 'h', '1'));

      // some files don't have dvhe or dvh1 tag set up but have Dolby Vision side data
      if (!isDvhe && !isDvh1 && m_hints.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
      {
        // page 10, table 2 from https://professional.dolby.com/siteassets/content-creation/dolby-vision-for-content-creators/dolby-vision-streams-within-the-http-live-streaming-format-v2.0-13-november-2018.pdf
        if (m_hints.codec_tag == MKTAG('h', 'v', 'c', '1'))
          isDvh1 = true;
        else
          isDvhe = true;
      }

      if (!removeDovi && (isDvhe || isDvh1))
      {
        bool displaySupportsDovi{false};
        bool mediaCodecSupportsDovi{false};
        std::tie(displaySupportsDovi, mediaCodecSupportsDovi) =
            CAndroidUtils::GetDolbyVisionCapabilities();

        // For Dolby Vision profiles that don't have HDR10 fallback, always use
        // the dvhe decoder even if the display not supports Dolby Vision.
        // For profiles that has HDR10 fallback (7, 8) is better use HEVC decoder to
        // ensure HDR10 output if display is not DV capable.
        const bool notHasHDR10fallback =
            (m_hints.dovi.dv_profile == 4 || m_hints.dovi.dv_profile == 5);

        if (mediaCodecSupportsDovi && (displaySupportsDovi || notHasHDR10fallback))
        {
          m_mime = "video/dolby-vision";
          m_formatname = isDvhe ? "amc-dvhe" : "amc-dvh1";
          profile = 0; // not an HEVC profile

          switch (m_hints.dovi.dv_profile)
          {
            case 0:
            case 1:
            case 2:
            case 3:
            case 6:
              // obsolete profiles that are not supported in current applications.
              // 0 is ignored in case the AVDOVIDecoderConfigurationRecord hint is unset.
              break;
            case 4:
              profile = CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvheDtr;
              break;
            case 5:
              profile = CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvheStn;
              break;
            case 7:
              // set profile 8 when converting
              if (convertDovi && CJNIBase::GetSDKVersion() >= 27)
                profile = CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvheSt;

              // Profile 7 is not commonly supported. Not setting the profile here
              // allows to pick the first available Dolby Vision codec.
              // profile = CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvheDtb;
              break;
            case 8:
              if (CJNIBase::GetSDKVersion() >= 27)
                profile = CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvheSt;
              break;
            case 9:
              if (CJNIBase::GetSDKVersion() >= 27)
                profile = CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvavSe;
              break;
            default:
              break;
          }
        }
      }

      // check for hevc-hvcC and convert to h265-annex-b
      if (m_hints.extradata && !m_hints.cryptoSession)
      {
        m_bitstream = std::make_unique<CBitstreamConverter>();
        if (!m_bitstream->Open(m_hints.codec, m_hints.extradata.GetData(),
                               m_hints.extradata.GetSize()))
        {
          m_bitstream.reset();
        }

        if (m_bitstream)
        {
          m_bitstream->SetRemoveDovi(removeDovi);
          m_bitstream->SetRemoveHdr10Plus(removeHdr10Plus);
          m_bitstream->SetDoviZeroLevel5(doviZeroLevel5);

          // Only set for profile 7, container hint allows to skip parsing unnecessarily
          if (m_hints.dovi.dv_profile == 7)
          {
            CLog::Log(LOGDEBUG,
                      "CDVDVideoCodecAndroidMediaCodec::Open Dolby Vision compatibility mode "
                      "enabled: {}",
                      convertDovi);

            m_bitstream->SetConvertDovi(convertDovi);
          }
        }
      }

      if (m_mime == "video/hevc" && !m_hints.cryptoSession &&
          m_hints.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67)
        OpenHlgFilter();

      break;
    }
    case AV_CODEC_ID_WMV3:
      if (m_hints.extradata.GetSize() == 4 || m_hints.extradata.GetSize() == 5)
      {
        // Convert to SMPTE 421M-2006 Annex-L
        static uint8_t annexL_hdr1[] = {0x8e, 0x01, 0x00, 0xc5, 0x04, 0x00, 0x00, 0x00};
        static uint8_t annexL_hdr2[] = {0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        m_hints.extradata = FFmpegExtraData(36);

        unsigned int offset = 0;
        char buf[4];
        memcpy(m_hints.extradata.GetData(), annexL_hdr1, sizeof(annexL_hdr1));
        offset += sizeof(annexL_hdr1);
        memcpy(m_hints.extradata.GetData() + offset, hints.extradata.GetData(), 4);
        offset += 4;
        AV_WL32(buf, hints.height);
        memcpy(m_hints.extradata.GetData() + offset, buf, 4);
        offset += 4;
        AV_WL32(buf, hints.width);
        memcpy(m_hints.extradata.GetData() + offset, buf, 4);
        offset += 4;
        memcpy(m_hints.extradata.GetData() + offset, annexL_hdr2, sizeof(annexL_hdr2));
      }

      m_mime = "video/x-ms-wmv";
      m_formatname = "amc-wmv";
      break;
    case AV_CODEC_ID_VC1:
    {
      if (m_hints.extradata.GetSize() < 16)
        goto FAIL;

      // Reduce extradata to first SEQ header
      unsigned int seq_offset = 0;
      for (; seq_offset <= m_hints.extradata.GetSize() - 4; ++seq_offset)
      {
        const uint8_t* ptr = m_hints.extradata.GetData() + seq_offset;
        if (ptr[0] == 0x00 && ptr[1] == 0x00 && ptr[2] == 0x01 && ptr[3] == 0x0f)
          break;
      }
      if (seq_offset > m_hints.extradata.GetSize() - 4)
        goto FAIL;

      if (seq_offset)
      {
        hints.extradata = FFmpegExtraData(hints.extradata.GetData() + seq_offset,
                                          hints.extradata.GetSize() - seq_offset);
      }

      m_mime = "video/wvc1";
      m_formatname = "amc-vc1";
      break;
    }
    case AV_CODEC_ID_AV1:
    {
      switch (m_hints.profile)
      {
        case AV_PROFILE_AV1_MAIN:
          profile = CJNIMediaCodecInfoCodecProfileLevel::AV1ProfileMain8;
          break;
        case AV_PROFILE_AV1_HIGH:
        case AV_PROFILE_AV1_PROFESSIONAL:
          goto FAIL;
          break;
        default:
          break;
      }
      m_mime = "video/av01";
      m_formatname = "amc-av1";

      if (m_hints.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION && m_hints.dovi.dv_profile == 10)
      {
        bool displaySupportsDovi{false};
        bool mediaCodecSupportsDovi{false};
        std::tie(displaySupportsDovi, mediaCodecSupportsDovi) =
            CAndroidUtils::GetDolbyVisionCapabilities();

        const bool notHasHDRfallback = (m_hints.dovi.dv_bl_signal_compatibility_id == 0 ||
                                        m_hints.dovi.dv_bl_signal_compatibility_id == 2 ||
                                        m_hints.dovi.dv_bl_signal_compatibility_id == 3);

        if (mediaCodecSupportsDovi && (displaySupportsDovi || notHasHDRfallback))
        {
          m_mime = "video/dolby-vision";
          m_formatname = "amc-dav1";
          profile = CJNIBase::GetSDKVersion() >= 30
                        ? CJNIMediaCodecInfoCodecProfileLevel::DolbyVisionProfileDvav110
                        : 1024;
        }
      }

      m_hints.extradata = {};
      break;
    }
    default:
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Open Unknown hints.codec({})",
                hints.codec);
      goto FAIL;
      break;
  }

  if (m_crypto)
  {
    delete m_crypto;
    m_crypto = nullptr;
  }

  if (m_hints.cryptoSession)
  {
    if (m_hints.cryptoSession->keySystem == CRYPTO_SESSION_SYSTEM_WIDEVINE)
      uuid = CJNIUUID(0xEDEF8BA979D64ACELL, 0xA3C827DCD51D21EDLL);
    else if (m_hints.cryptoSession->keySystem == CRYPTO_SESSION_SYSTEM_PLAYREADY)
      uuid = CJNIUUID(0x9A04F07998404286LL, 0xAB92E65BE0885F95LL);
    else if (m_hints.cryptoSession->keySystem == CRYPTO_SESSION_SYSTEM_WISEPLAY)
      uuid = CJNIUUID(0X3D5E6D359B9A41E8LL, 0XB843DD3C6E72C42CLL);
    else if (m_hints.cryptoSession->keySystem == CRYPTO_SESSION_SYSTEM_CLEARKEY)
      uuid = CJNIUUID(0XE2719D58A985B3C9LL, 0X781AB030AF78D30ELL);
    else
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open Unsupported crypto-keysystem {}",
                m_hints.cryptoSession->keySystem);
      goto FAIL;
    }
    CJNIMediaCrypto crypto(uuid, std::vector<char>(m_hints.cryptoSession->sessionId.begin(),
                                                   m_hints.cryptoSession->sessionId.end()));
    m_needSecureDecoder =
        crypto.requiresSecureDecoderComponent(m_mime) &&
        (m_hints.cryptoSession->flags & DemuxCryptoSession::FLAG_SECURE_DECODER) != 0;

    CLog::Log(
        LOGINFO,
        "CDVDVideoCodecAndroidMediaCodec::Open Secure decoder requested: {} (stream flags: {})",
        m_needSecureDecoder ? "true" : "false", m_hints.cryptoSession->flags);
  }

  m_codec = nullptr;
  codecInfos = CJNIMediaCodecList(CJNIMediaCodecList::REGULAR_CODECS).getCodecInfos();

  for (const CJNIMediaCodecInfo& codec_info : codecInfos)
  {
    if (codec_info.isEncoder())
      continue;

    m_codecname = codec_info.getName();
    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_VIDEOPLAYER_USEDECODERFILTER) &&
        (!CServiceBroker::GetDecoderFilterManager()->isValid(m_codecname, m_hints)))
    {
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Open: Codec disabled: {}", m_codecname);
      continue;
    }

    CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::Open Testing codec: {}", m_codecname);

    CJNIMediaCodecInfoCodecCapabilities codec_caps = codec_info.getCapabilitiesForType(m_mime);
    if (xbmc_jnienv()->ExceptionCheck())
    {
      // Unsupported type?
      xbmc_jnienv()->ExceptionDescribe();
      xbmc_jnienv()->ExceptionClear();

      if (m_mime == "video/wvc1")
      {
        // There is some confusion for video/VC1 vs. video/wvc1 especially on Sony devices, while
        // IANA defines VC-1 as video/vc1, Android API defines it as video/wvc1 - be nice and test it
        const bool isVC1 = StringUtils::Contains(m_codecname, "vc1", true);
        if (!isVC1)
          continue;

        const std::array<const std::string, 2> mimes = {"video/VC1", "video/vc1"};
        bool success = false;
        for (const auto& v : mimes)
        {
          codec_caps = codec_info.getCapabilitiesForType(v);
          if (xbmc_jnienv()->ExceptionCheck())
          {
            xbmc_jnienv()->ExceptionDescribe();
            xbmc_jnienv()->ExceptionClear();
          }
          else
          {
            m_mime = v;
            CLog::Log(LOGDEBUG, "Successfully replaced VC1 mime type to {}", m_mime);
            success = true;
            break;
          }
        }
        if (!success)
          continue;
      }
      else
      {
        continue;
      }
    }

    bool codecIsSecure(
        m_codecname.find(".secure") != std::string::npos ||
        codec_caps.isFeatureSupported(CJNIMediaCodecInfoCodecCapabilities::FEATURE_SecurePlayback));
    if (m_needSecureDecoder)
    {
      if (!codecIsSecure)
        m_codecname += ".secure";
    }
    else if (codecIsSecure)
    {
      CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::Open skipping insecure decoder while "
                         "secure decoding is required");
      continue;
    }

    if (profile)
    {
      std::vector<CJNIMediaCodecInfoCodecProfileLevel> profileLevels = codec_caps.profileLevels();
      if (std::find_if(profileLevels.cbegin(), profileLevels.cend(),
                       [&](const CJNIMediaCodecInfoCodecProfileLevel& profileLevel) {
                         return profileLevel.profile() == profile;
                       }) == profileLevels.cend())
      {
        CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open: Profile {} not supported",
                  profile);
        if (CServiceBroker::GetSettingsComponent()
                ->GetAdvancedSettings()
                ->m_videoBypassCodecProfile)
          CLog::Log(
              LOGINFO,
              "CDVDVideoCodecAndroidMediaCodec::Open: Ignore profile not supported for the codec");
        else
          continue;
      }
    }

    std::vector<std::string> types = codec_info.getSupportedTypes();
    // return the 1st one we find, that one is typically 'the best'
    for (size_t j = 0; j < types.size(); ++j)
    {
      if (types[j] == m_mime)
      {
        m_codec = std::make_shared<CJNIMediaCodec>(CJNIMediaCodec::createByCodecName(m_codecname));
        if (xbmc_jnienv()->ExceptionCheck())
        {
          xbmc_jnienv()->ExceptionDescribe();
          xbmc_jnienv()->ExceptionClear();
          m_codec = nullptr;
        }
        if (!m_codec)
        {
          CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open cannot create codec");
          continue;
        }
        m_tunnelSupported = codec_caps.isFeatureSupported(
            CJNIMediaCodecInfoCodecCapabilities::FEATURE_TunneledPlayback);
        break;
      }
    }
    if (m_codec)
      break;
  }
  if (!m_codec)
  {
    CLog::Log(LOGERROR,
              "CDVDVideoCodecAndroidMediaCodec::Open Failed to create Android MediaCodec");
    goto FAIL;
  }

  if (m_hints.cryptoSession)
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Open Initializing MediaCrypto");

    m_crypto =
        new CJNIMediaCrypto(uuid, std::vector<char>(m_hints.cryptoSession->sessionId.begin(),
                                                    m_hints.cryptoSession->sessionId.end()));

    if (!m_crypto)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open MediaCrypto creation failed");
      goto FAIL;
    }
  }

  if (m_render_surface)
  {
    m_jnivideoview.reset(jni::CJNIXBMCVideoView::createVideoView(this));
    if (!m_jnivideoview || !m_jnivideoview->waitForSurface(2000))
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Open VideoView creation failed!!");
      goto FAIL;
    }
  }

  // setup a YUV420P VideoPicture buffer.
  // first make sure all properties are reset.
  m_videobuffer.Reset();

  m_videobuffer.iWidth  = m_hints.width;
  m_videobuffer.iHeight = m_hints.height;
  // these will get reset to crop values later
  m_videobuffer.iDisplayWidth  = m_hints.width;
  m_videobuffer.iDisplayHeight = m_hints.height;

  if (m_render_surface && !m_needSecureDecoder && !m_tunnelDisabled && m_tunnelSupported &&
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoMediaCodecTunneling &&
      !m_processInfo.IsTunnelingAllowed())
    CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::Open tunneled playback: false (no RAW "
                       "passthrough audio expected)");
  else if (m_render_surface && !m_needSecureDecoder && !m_tunnelDisabled && m_tunnelSupported &&
           CServiceBroker::GetSettingsComponent()
               ->GetAdvancedSettings()
               ->m_videoMediaCodecTunneling)
  {
    CJNIAudioManager audioManager(CXBMCApp::getSystemService(CJNIContext::AUDIO_SERVICE));
    m_audioSessionId = audioManager.generateAudioSessionId();
    if (xbmc_jnienv()->ExceptionCheck())
    {
      xbmc_jnienv()->ExceptionClear();
      m_audioSessionId = 0;
    }
    m_tunneled = m_audioSessionId > 0;
    CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::Open tunneled playback: {} (session {})",
              m_tunneled, m_audioSessionId);
  }
  m_tunnelPts.clear();
  m_tunnelLastPts = DVD_NOPTS_VALUE;
  m_tunnelDropPts.clear();
  m_tunnelLastInput = 0;
  m_tunnelNoAudioSince = 0;
  m_tunnelShown = false;
  m_tunnelPaced = false;
  m_tunnelPrevCall = 0;

  if (!ConfigureMediaCodec())
  {
    if (m_tunneled)
    {
      CLog::Log(LOGWARNING,
                "CDVDVideoCodecAndroidMediaCodec::Open tunneled configure/start failed, "
                "retrying without tunneled playback");
      m_tunnelDisabled = true;
      m_tunneled = false;
      m_audioSessionId = 0;
      if (m_codec)
      {
        m_codec->setCallback(jni::jhobject(nullptr));
        xbmc_jnienv()->ExceptionClear();
        m_codec->release();
        xbmc_jnienv()->ExceptionClear();
        m_codec = nullptr;
      }
      if (m_crypto)
      {
        delete m_crypto;
        m_crypto = nullptr;
      }
      if (m_jnivideoview)
      {
        m_jnivideoview->release();
        m_jnivideoview.reset();
      }
      m_bitstream.reset();
      av_bsf_free(&m_hlgFilter);
      av_packet_free(&m_hlgPacket);
      m_state = MEDIACODEC_STATE_STOPPED;
      m_InstanceGuard.exchange(false);
      CDVDStreamInfo retryHints = m_openHints;
      CDVDCodecOptions retryOptions = m_openOptions;
      return Open(retryHints, retryOptions);
    }
    goto FAIL;
  }

  if (m_tunneled)
  {
    CAndroidTunnel::SetSessionId(m_audioSessionId);
    m_processInfo.SetVideoTunneled(true);
    const bool decodeOnlySupported =
        CJNIBase::GetSDKVersion() >= 34 && CJNIMediaCodec::BUFFER_FLAG_DECODE_ONLY != 0;
    m_processInfo.SetVideoSeekToKeyFrame(!decodeOnlySupported);
  }
  else
  {
    m_processInfo.SetTunnelingAllowed(false);
    m_processInfo.SetVideoSeekToKeyFrame(false);
  }

  if (m_codecname.starts_with("OMX.Nvidia"))
    m_invalidPTSValue = AV_NOPTS_VALUE;
  else if (m_codecname.starts_with("OMX.MTK") || m_codecname.starts_with("c2.mtk") ||
           m_codecname.starts_with("OMX.MS."))
    m_invalidPTSValue = -1; //Use DTS
  else
    m_invalidPTSValue = 0;

  CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::Open Using codec: {}", m_codecname);

  m_opened = true;

  m_processInfo.SetVideoDecoderName(m_formatname, true );
  m_processInfo.SetVideoPixelFormat(m_render_surface ? "Surface" : "EGL");
  m_processInfo.SetVideoDimensions(m_hints.width, m_hints.height);
  m_processInfo.SetVideoDeintMethod("hardware");
  m_processInfo.SetVideoDAR(m_hints.aspect);

  m_videoBufferPool = std::make_shared<CMediaCodecVideoBufferPool>(m_codec);

  UpdateFpsDuration();

  return true;

FAIL:
  m_tunneled = false;
  m_InstanceGuard.exchange(false);
  ReleaseSurfaceTexture();
  if (m_crypto)
  {
    delete m_crypto;
    m_crypto = nullptr;
  }

  if (m_jnivideoview)
  {
    m_jnivideoview->release();
    m_jnivideoview.reset();
  }

  m_codec = nullptr;

  m_bitstream.reset();
  av_bsf_free(&m_hlgFilter);
  av_packet_free(&m_hlgPacket);

  return false;
}

void CDVDVideoCodecAndroidMediaCodec::Dispose()
{
  if (!m_opened)
    return;

  CLog::LogF(LOGDEBUG, "call");

  if (m_tunneled)
  {
    CAndroidTunnel::SetSessionId(0);
    m_processInfo.SetVideoTunneled(false);
    m_processInfo.SetVideoSeekToKeyFrame(false);
    m_tunneled = false;
  }
  m_tunnelReopen = false;
  m_tunnelPts.clear();
  m_tunnelLastPts = DVD_NOPTS_VALUE;
  m_tunnelDropPts.clear();
  m_tunnelLastInput = 0;

  if (m_videoBufferPool)
  {
    m_videoBufferPool->ResetMediaCodec();
    m_videoBufferPool = nullptr;
  }

  m_videobuffer.iFlags = 0;

  if (m_codec)
  {
    {
      std::lock_guard<std::mutex> lock(m_queueMutex);
      m_acceptingCallbacks = false;
    }
    this->CJNIXBMCMediaCodecCallback::resetGeneration();

    // clear associated callback
    m_codec->setCallback(jni::jhobject(nullptr));
    xbmc_jnienv()->ExceptionClear();
    m_codec->stop();
    xbmc_jnienv()->ExceptionClear();
    m_codec->release();
    xbmc_jnienv()->ExceptionClear();
    m_codec = nullptr;
    m_state = MEDIACODEC_STATE_STOPPED;
  }

  // remove instance preventing future callbacks
  Unregister();

  ReleaseSurfaceTexture();

  m_InstanceGuard.exchange(false);
  if (m_render_surface)
  {
    m_jnivideoview->release();
    m_jnivideoview.reset();
  }

  m_bitstream.reset();
  av_bsf_free(&m_hlgFilter);
  av_packet_free(&m_hlgPacket);

  m_opened = false;
}

bool CDVDVideoCodecAndroidMediaCodec::AddData(const DemuxPacket &packet)
{
  // tunneled, but the audio cannot be tunneled anymore: keep the packet for the reopened decoder
  if (!m_opened || m_state == MEDIACODEC_STATE_STOPPED ||
      (m_tunneled && !m_processInfo.IsTunnelingAllowed()))
    return false;

  double pts(packet.pts), dts(packet.dts);

  if (m_hints.ptsinvalid)
    pts = DVD_NOPTS_VALUE;

  uint8_t *pData(packet.pData);
  size_t iSize(packet.iSize);

  if (m_state == MEDIACODEC_STATE_ENDOFSTREAM || m_state == MEDIACODEC_STATE_ERROR)
  {
    // We received a packet but already reached EOS or Error. Reset...
    Reset();
  }

  if (pData && iSize)
  {
    int indexInputBuffer{-1};
    {
      std::lock_guard<std::mutex> lock(m_queueMutex);
      if (!m_inputBuffers.empty())
      {
        indexInputBuffer = m_inputBuffers.front();
        m_inputBuffers.pop_front();
      }
    }

    if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
      CLog::Log(LOGDEBUG,
                "CDVDVideoCodecAndroidMediaCodec::AddData dts:{:0.2f} pts:{:0.2f} sz:{} "
                "indexBuffer:{} current state ({})",
                dts, pts, packet.iSize, indexInputBuffer, m_state);
    else if (m_state != MEDIACODEC_STATE_RUNNING)
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::AddData current state ({})", m_state);

    if (indexInputBuffer >= 0)
    {
      if (!(m_state == MEDIACODEC_STATE_FLUSHED || m_state == MEDIACODEC_STATE_RUNNING))
      {
        CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::AddData: Wrong state ({})", m_state);
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_inputBuffers.push_front(indexInputBuffer);
        return false;
      }

      if (m_mpeg2_sequence && CBitstreamConverter::mpeg2_sequence_header(pData, iSize, m_mpeg2_sequence))
      {
        m_hints.fpsrate = m_mpeg2_sequence->fps_rate;
        m_hints.fpsscale = m_mpeg2_sequence->fps_scale;
        m_hints.width    = m_mpeg2_sequence->width;
        m_hints.height   = m_mpeg2_sequence->height;
        m_hints.aspect = static_cast<double>(m_mpeg2_sequence->ratio);

        m_processInfo.SetVideoDAR(m_hints.aspect);
        UpdateFpsDuration();
      }

      // we have an input buffer, fill it.
      if (pData && m_bitstream)
      {
        m_bitstream->Convert(pData, iSize);

        if (m_state == MEDIACODEC_STATE_FLUSHED && !m_bitstream->CanStartDecode())
        {
          CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::AddData: waiting for keyframe (bitstream)");
          std::lock_guard<std::mutex> lock(m_queueMutex);
          m_inputBuffers.push_front(indexInputBuffer);
          return true;
        }

        iSize = m_bitstream->GetConvertSize();
        pData = m_bitstream->GetConvertBuffer();
      }

      uint8_t* unfilteredData = pData;
      const size_t unfilteredSize = iSize;
      if (m_hlgFilter)
        FilterHlg(pData, iSize);

      if (m_state == MEDIACODEC_STATE_FLUSHED)
        m_state = MEDIACODEC_STATE_RUNNING;

      CJNIByteBuffer buffer = m_codec->getInputBuffer(indexInputBuffer);
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::AddData: getInputBuffer failed");
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_inputBuffers.push_front(indexInputBuffer);
        return false;
      }

      const jlong cap = xbmc_jnienv()->GetDirectBufferCapacity(buffer.get_raw());
      const size_t out_size = cap > 0 ? static_cast<size_t>(cap) : 0;
      // The filter can add VUI fields to the SPS, don't truncate the packet because of that
      if (iSize > out_size && unfilteredSize <= out_size)
      {
        pData = unfilteredData;
        iSize = unfilteredSize;
      }
      if (iSize > out_size)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::AddData: iSize({}) > size({})", iSize,
                  out_size);
        iSize = out_size;
      }
      uint8_t* dst_ptr = (uint8_t*)xbmc_jnienv()->GetDirectBufferAddress(buffer.get_raw());

      CJNIMediaCodecCryptoInfo* cryptoInfo(nullptr);
      if (m_crypto && packet.cryptoInfo)
      {
        std::vector<int> clearBytes(packet.cryptoInfo->clearBytes,
                                    packet.cryptoInfo->clearBytes +
                                        packet.cryptoInfo->numSubSamples);
        std::vector<int> cipherBytes(packet.cryptoInfo->cipherBytes,
                                     packet.cryptoInfo->cipherBytes +
                                         packet.cryptoInfo->numSubSamples);

        cryptoInfo = new CJNIMediaCodecCryptoInfo();
        cryptoInfo->set(
            packet.cryptoInfo->numSubSamples, clearBytes, cipherBytes,
            std::vector<char>(std::begin(packet.cryptoInfo->kid), std::end(packet.cryptoInfo->kid)),
            std::vector<char>(std::begin(packet.cryptoInfo->iv), std::end(packet.cryptoInfo->iv)),
            packet.cryptoInfo->mode == CJNIMediaCodec::CRYPTO_MODE_AES_CBC
                ? CJNIMediaCodec::CRYPTO_MODE_AES_CBC
                : CJNIMediaCodec::CRYPTO_MODE_AES_CTR);

        CJNIMediaCodecCryptoInfoPattern cryptoInfoPattern(packet.cryptoInfo->cryptBlocks,
                                                          packet.cryptoInfo->skipBlocks);
        cryptoInfo->setPattern(cryptoInfoPattern);
      }
      if (dst_ptr)
      {
        // Codec specifics
        switch(m_hints.codec)
        {
          case AV_CODEC_ID_VC1:
          {
            if (iSize >= 4 && pData[0] == 0x00 && pData[1] == 0x00 && pData[2] == 0x01 &&
                (pData[3] == 0x0d || pData[3] == 0x0f))
              memcpy(dst_ptr, pData, iSize);
            else if (out_size < 4)
            {
              CLog::Log(LOGERROR,
                        "CDVDVideoCodecAndroidMediaCodec::AddData: VC-1 buffer too small ({})",
                        out_size);
              iSize = 0;
            }
            else
            {
              dst_ptr[0] = 0x00;
              dst_ptr[1] = 0x00;
              dst_ptr[2] = 0x01;
              dst_ptr[3] = 0x0d;
              iSize = std::min<size_t>(iSize, out_size - 4);
              memcpy(dst_ptr + 4, pData, iSize);
              iSize += 4;
            }

            break;
          }

          default:
            memcpy(dst_ptr, pData, iSize);
            break;
        }
      }


      // Translate from VideoPlayer dts/pts to MediaCodec pts,
      // pts WILL get re-ordered by MediaCodec if needed.
      // Do not try to pass pts as a unioned double/int64_t,
      // some android devices will diddle with presentationTimeUs
      // and you will get NaN back and VideoPlayerVideo will barf.
      if (m_dtsShift == DVD_NOPTS_VALUE)
        m_dtsShift = (dts == DVD_NOPTS_VALUE) ? 0 : dts;

      int64_t presentationTimeUs = m_invalidPTSValue;
      double tpts = DVD_NOPTS_VALUE;
      if (m_tunneled)
      {
        // the codec renders by itself against the audio timestamps: keep VideoPlayer's timeline
        tpts = (pts != DVD_NOPTS_VALUE) ? pts : dts;
        // a packet without timestamps follows the previous one by a frame
        // (decode order: approximate for reordered streams, but it keeps the start sync going)
        if (tpts == DVD_NOPTS_VALUE && m_tunnelLastPts != DVD_NOPTS_VALUE)
          tpts = m_tunnelLastPts +
                 std::clamp<double>(m_fpsDuration, DVD_TIME_BASE / 120, DVD_TIME_BASE / 5);
        // the audio offset delays the video (like the render manager does without tunneling)
        presentationTimeUs =
            (tpts != DVD_NOPTS_VALUE)
                ? static_cast<int64_t>(tpts + TunnelVideoDelay()) + CAndroidTunnel::PTS_OFFSET_US
                : 0;
        m_tunnelLastInput = CurrentHostCounter();
      }
      else if (pts != DVD_NOPTS_VALUE)
      {
        presentationTimeUs = (pts - m_dtsShift);
        m_useDTSforPTS = false;
      }
      else if ((presentationTimeUs < 0 || m_useDTSforPTS) && dts != DVD_NOPTS_VALUE)
        presentationTimeUs = (dts - m_dtsShift);
      else
        presentationTimeUs = 0;

      int flags = 0;
      if (m_tunneled && (m_codecControlFlags & DVD_CODEC_CTRL_DROP) &&
          CJNIBase::GetSDKVersion() >= 34 && CJNIMediaCodec::BUFFER_FLAG_DECODE_ONLY != 0)
        flags |= CJNIMediaCodec::BUFFER_FLAG_DECODE_ONLY;
      int offset = 0;

      if (!cryptoInfo)
        m_codec->queueInputBuffer(indexInputBuffer, offset, iSize, presentationTimeUs, flags);
      else
      {
        m_codec->queueSecureInputBuffer(indexInputBuffer, offset, *cryptoInfo, presentationTimeUs,
                                        flags);
        delete cryptoInfo, cryptoInfo = nullptr;
      }
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::AddData error");
      }
      else if (m_tunneled && tpts != DVD_NOPTS_VALUE)
      {
        m_tunnelLastPts = tpts;
        m_tunnelPts.insert(tpts);
        // the player drops these pictures (before the seek target)
        if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
          m_tunnelDropPts.insert(tpts);
      }
    }
    else
      return false;
  }
  return true;
}

void CDVDVideoCodecAndroidMediaCodec::Reset()
{
  if (!m_opened)
    return;

  if (m_codec)
  {
    // now we can flush the actual MediaCodec object
    CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Reset Current state ({})", m_state);
    // stopped with its surface (app in the background): nothing to flush, surfaceCreated()
    // configures it again or has it reopened
    const bool stopped = m_state == MEDIACODEC_STATE_STOPPED;
    if (!stopped)
    {
      {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_acceptingCallbacks = false;
        // preserve unapplied format change
        for (auto it = m_outputBuffers.rbegin(); it != m_outputBuffers.rend(); ++it)
        {
          if (it->format.has_value())
          {
            m_pendingOutputFormat = std::move(it->format);
            break;
          }
        }
        m_inputBuffers.clear();
        m_outputBuffers.clear();
      }

      // No output buffer may be released between flush() and its invalidation
      std::unique_lock lock(m_videoBufferPool->GetCriticalSection());

      m_codec->flush();
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Reset: flush failed");
      }

      // flush() hands all output buffers back to MediaCodec, their indices are invalid now
      m_videoBufferPool->InvalidateMediaCodecBuffers();

      {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        // preserve unapplied format change
        for (auto it = m_outputBuffers.rbegin(); it != m_outputBuffers.rend(); ++it)
        {
          if (it->format.has_value())
          {
            m_pendingOutputFormat = std::move(it->format);
            break;
          }
        }
        m_inputBuffers.clear();
        m_outputBuffers.clear();
      }
    }

    if (stopped)
    {
    }
    else if (m_state == MEDIACODEC_STATE_ERROR)
    {
      {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_pendingOutputFormat.reset();
      }
      m_codec->stop();
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Reset: stop failed");
      }
      ConfigureMediaCodec();
      if (m_state != MEDIACODEC_STATE_ERROR)
        m_state = MEDIACODEC_STATE_FLUSHED;
    }
    else
    {
      {
        std::lock_guard<std::mutex> queueLock(m_queueMutex);
        m_inputBuffers.clear();
        m_outputBuffers.clear();
        m_acceptingCallbacks = true;
      }
      m_state = MEDIACODEC_STATE_FLUSHED;

      // advance generation in Java and call start() on the same Looper
      // ensuring no stale callbacks get through and no new callbacks are missed
      this->CJNIXBMCMediaCodecCallback::flushAndRestart(*m_codec);
    }

    // Invalidate our local VideoPicture bits
    m_videobuffer.pts = DVD_NOPTS_VALUE;
    m_tunnelPts.clear();
    m_tunnelLastPts = DVD_NOPTS_VALUE;
    m_tunnelDropPts.clear();
    m_tunnelLastInput = 0;
    m_tunnelShown = false;
    m_tunnelPaced = false;
    m_tunnelPrevCall = 0;
    m_tunnelNoAudioSince = 0;

    m_dtsShift = DVD_NOPTS_VALUE;

    if (m_bitstream)
      m_bitstream->ResetStartDecode();
  }
}

bool CDVDVideoCodecAndroidMediaCodec::Reconfigure(CDVDStreamInfo &hints)
{
  // a tunneled codec is bound to its audio session and start state: open it again
  if (m_tunneled)
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Reconfigure: false (tunneled)");
    return false;
  }
  // The codec and the bitstream converter are set up with the SPS/PPS of the extradata.
  // The rotation is applied at configure time and Equal() does not compare it.
  if (m_hints.orientation == hints.orientation &&
      m_hints.Equal(hints, CDVDStreamInfo::COMPARE_ALL & ~CDVDStreamInfo::COMPARE_ID))
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Reconfigure: true");
    m_hints = hints;
    return true;
  }
  CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::Reconfigure: false");
  return false;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecAndroidMediaCodec::GetPicture(VideoPicture* pVideoPicture)
{
  if (!m_opened)
    return VC_NONE;

  // tunneled, but the audio cannot be tunneled anymore (AddData takes no input): reopen without,
  // also from an error, but not without a surface (app in the background, see surfaceCreated())
  if (m_tunneled && !m_processInfo.IsTunnelingAllowed() && m_state != MEDIACODEC_STATE_STOPPED)
  {
    CLog::Log(LOGWARNING, "CDVDVideoCodecAndroidMediaCodec: audio cannot be tunneled, reopening "
                          "without tunneled playback");
    m_tunnelDisabled = true;
    return VC_REOPEN;
  }

  if (m_state == MEDIACODEC_STATE_ERROR || m_state == MEDIACODEC_STATE_ENDOFSTREAM)
    return VC_EOF;

  if (m_tunneled)
  {
    // the surface came back after the app was in the background, see surfaceCreated()
    if (m_tunnelReopen.exchange(false))
    {
      CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec: surface back, reopening the tunnel");
      return VC_REOPEN;
    }
    return GetTunnelPicture(pVideoPicture);
  }

  if (m_OutputDuration < m_fpsDuration || (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) != 0)
  {
    m_videobuffer.videoBuffer = pVideoPicture->videoBuffer;

    int retgp = GetOutputPicture();

    if (retgp > 0)
    {
      pVideoPicture->videoBuffer = nullptr;
      pVideoPicture->SetParams(m_videobuffer);
      pVideoPicture->videoBuffer = m_videobuffer.videoBuffer;

      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CDVDVideoCodecAndroidMediaCodec::GetPicture index: {}, pts:{:0.4f}",
                static_cast<CMediaCodecVideoBuffer*>(m_videobuffer.videoBuffer)->GetBufferId(),
                pVideoPicture->pts);

      m_videobuffer.videoBuffer = nullptr;

      return VC_PICTURE;
    }
    else
    {
      m_videobuffer.videoBuffer = nullptr;
      if (retgp == -1 || m_state == MEDIACODEC_STATE_WAIT_ENDOFSTREAM) // EOS
      {
        m_state = (retgp == -2) ? MEDIACODEC_STATE_ERROR : MEDIACODEC_STATE_ENDOFSTREAM;
        CLog::Log(LOGDEBUG, LOGVIDEO, "CDVDVideoCodecAndroidMediaCodec::GetPicture VC_EOF");
        return VC_EOF;
      }
    }
  }
  else
    m_OutputDuration = 0;

  if ((m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) == 0)
  {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (!m_inputBuffers.empty())
    {
      CLog::Log(LOGDEBUG, LOGVIDEO, "CDVDVideoCodecAndroidMediaCodec::GetPicture VC_BUFFER");
      return VC_BUFFER;
    }
  }
  else if (m_state == MEDIACODEC_STATE_RUNNING)
  {
    SignalEndOfStream();
    m_state = MEDIACODEC_STATE_WAIT_ENDOFSTREAM;
  }
  else if (m_state == MEDIACODEC_STATE_FLUSHED)
    return VC_EOF;

  return VC_NONE;
}

// the audio offset, which the render manager applies to the video; limited so that the decoder
// timestamps stay positive (they are offset by PTS_OFFSET_US)
double CDVDVideoCodecAndroidMediaCodec::TunnelVideoDelay()
{
  constexpr double MAX_DELAY = DVD_SEC_TO_TIME(5.0);
  return std::clamp(
      DVD_SEC_TO_TIME(static_cast<double>(m_processInfo.GetVideoSettings().m_AudioDelay)),
      -MAX_DELAY, MAX_DELAY);
}

// Tunneled mode has no output buffers: the codec renders each frame when the audio clock reaches
// it. VideoPlayer still gets one placeholder picture per frame (in presentation order) so that
// its clock, the render manager and the video surface position keep working.
CDVDVideoCodec::VCReturn CDVDVideoCodecAndroidMediaCodec::GetTunnelPicture(
    VideoPicture* pVideoPicture)
{
  constexpr size_t REORDER_DEPTH = 16;
  constexpr int64_t AUDIO_TIMEOUT_S = 8;

  // fall back when no HW A/V sync audio feeds the tunnel for a while (none at all, or it went
  // away for good); counted from the first input after open/flush or from the detach
  // nor while paused: no audio is written then, as after the tunnel reopened during a pause
  if (CAndroidTunnel::IsAudioAttached() || m_processInfo.GetNewSpeed() == 0.0f)
    m_tunnelNoAudioSince = 0;
  else if (m_tunnelNoAudioSince == 0 && m_tunnelLastInput != 0)
    m_tunnelNoAudioSince = CurrentHostCounter();
  if (m_tunnelNoAudioSince != 0 &&
      CurrentHostCounter() - m_tunnelNoAudioSince > AUDIO_TIMEOUT_S * CurrentHostFrequency())
  {
    CLog::Log(LOGWARNING, "CDVDVideoCodecAndroidMediaCodec: no HW A/V sync audio joined the "
                          "tunnel, reopening without tunneled playback");
    m_tunnelDisabled = true;
    m_processInfo.SetTunnelingAllowed(false);
    return VC_REOPEN;
  }

  const bool drain = (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) != 0;
  bool haveInput;
  {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    haveInput = !m_inputBuffers.empty();
  }

  // The player did not call for a while: it waited for packets that did not come (stalled input).
  // A call without a picture after such a wait makes it take the stream for a still frame.
  const int64_t callNow = CurrentHostCounter();
  const bool playerWaited =
      m_tunnelPrevCall != 0 && callNow - m_tunnelPrevCall > CurrentHostFrequency() * 3 / 20;
  m_tunnelPrevCall = callNow;

  // no more input for a while (e.g. the player waits for the start): do not hold pictures back
  const bool inputStalled = m_tunnelLastInput != 0 &&
                            CurrentHostCounter() - m_tunnelLastInput > CurrentHostFrequency() / 10;
  // Once playing, hand the placeholders over shortly before they are due. The decoder takes
  // input up to the whole audio buffer (~2 s) ahead, but the render manager only has a few
  // buffers: placeholders that find none are dropped, and the subtitles, which are drawn with the
  // rendered placeholders, then change late, end early or are missed. The input is not held back.
  // Pacing starts once the clock runs after open/flush (the player may still drop the first
  // placeholder while it starts) and then also holds placeholders while the clock is paused
  // (buffering). Not after the player waited for input (see above), nor in trick play.
  bool due = true;
  if (!drain && !playerWaited && m_tunnelShown && !m_tunnelPts.empty() &&
      CAndroidTunnel::IsAudioAttached())
  {
    if (CDVDClock* clock = m_playerClock; clock && clock->GetClockSpeed() > 0)
    {
      if (!clock->IsPaused())
        m_tunnelPaced = true;
      if (m_tunnelPaced)
      {
        const double lead =
            std::clamp<double>(2.0 * m_fpsDuration, DVD_MSEC_TO_TIME(40), DVD_MSEC_TO_TIME(100));
        // the render manager presents them later by the audio offset
        due = *m_tunnelPts.begin() + TunnelVideoDelay() <= clock->GetClock() + lead;
      }
    }
  }

  if (!m_tunnelPts.empty() && due &&
      (drain || m_tunnelPts.size() > REORDER_DEPTH || !haveInput || inputStalled))
  {
    auto first = m_tunnelPts.begin();
    // the player hands back the previous placeholder, release it like GetOutputPicture does
    if (pVideoPicture->videoBuffer)
    {
      pVideoPicture->videoBuffer->Release();
      pVideoPicture->videoBuffer = nullptr;
    }
    m_videobuffer.videoBuffer = m_videoBufferPool->Get();
    static_cast<CMediaCodecVideoBuffer*>(m_videobuffer.videoBuffer)
        ->Set(-1, m_surfaceTexture, m_frameAvailable, m_jnivideoview);
    m_videobuffer.pts = *first;
    m_videobuffer.dts = DVD_NOPTS_VALUE;
    m_tunnelPts.erase(first);
    bool dropPacket = false;
    if (auto it = m_tunnelDropPts.find(m_videobuffer.pts); it != m_tunnelDropPts.end())
    {
      m_tunnelDropPts.erase(it);
      dropPacket = true;
    }

    pVideoPicture->videoBuffer = nullptr;
    pVideoPicture->SetParams(m_videobuffer);
    pVideoPicture->videoBuffer = m_videobuffer.videoBuffer;
    m_videobuffer.videoBuffer = nullptr;
    // The hardware shows the tunneled frames. The first placeholder after open/flush goes to the
    // renderer (to complete the player's start sync); the rest must not wait for render buffers,
    // which are freed by the clock that only starts once the tunnel has video. Once in sync they
    // are rendered when a buffer is free, for subtitles and the render position.
    // Placeholders of packets the player drops do not count, the player would drop the one shown.
    if (dropPacket)
      pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
    else if (m_tunnelShown)
      pVideoPicture->iFlags |= DVP_FLAG_NOWAIT;
    else
      m_tunnelShown = true;
    return VC_PICTURE;
  }

  if (drain)
    return VC_EOF;

  if (haveInput)
    return VC_BUFFER;

  std::unique_lock<std::mutex> lock(m_queueMutex);
  m_queueCond.wait_for(lock, std::chrono::milliseconds(10), [this]
                       { return !m_inputBuffers.empty() || m_state == MEDIACODEC_STATE_ERROR; });
  return m_inputBuffers.empty() ? VC_NONE : VC_BUFFER;
}

void CDVDVideoCodecAndroidMediaCodec::Reopen()
{
  CLog::Log(LOGINFO, "CDVDVideoCodecAndroidMediaCodec::Reopen (tunneling {})",
            m_tunnelDisabled ? "disabled" : "allowed");
  CAndroidTunnel::SetOutputLost(true);
  Dispose();
  // Dispose() removed this instance from the callback map, Open() does not add it back
  Reregister();
  CDVDStreamInfo hints = m_openHints;
  CDVDCodecOptions options = m_openOptions;
  if (!Open(hints, options))
    CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::Reopen failed");
}

void CDVDVideoCodecAndroidMediaCodec::SetCodecControl(int flags)
{
  if (m_codecControlFlags != flags)
  {
    CLog::LogFC(LOGDEBUG, LOGVIDEO, "{:x}->{:x}", m_codecControlFlags, flags);
    m_codecControlFlags = flags;
  }
}

unsigned CDVDVideoCodecAndroidMediaCodec::GetAllowedReferences()
{
  return 4;
}

void CDVDVideoCodecAndroidMediaCodec::SignalEndOfStream()
{
  CLog::LogF(LOGDEBUG, "state: {}", m_state);
  if (m_codec && (m_state == MEDIACODEC_STATE_RUNNING))
  {
    // Release all mediaodec output buffers to allow drain if we don't get inputbuffer early
    if (m_videoBufferPool)
    {
      CLog::LogF(LOGDEBUG, "ReleaseMediaCodecBuffers");
      m_videoBufferPool->ReleaseMediaCodecBuffers();
    }

    int indexInputBuffer{-1};
    {
      std::unique_lock<std::mutex> lock(m_queueMutex);

      if (m_inputBuffers.empty())
      {
        m_queueCond.wait_for(lock, std::chrono::milliseconds(100),
                             [this]
                             {
                               return !m_inputBuffers.empty() ||
                                      m_state == MEDIACODEC_STATE_ERROR ||
                                      m_state == MEDIACODEC_STATE_STOPPED;
                             });
      }

      if (!m_inputBuffers.empty() && m_state == MEDIACODEC_STATE_RUNNING)
      {
        indexInputBuffer = m_inputBuffers.front();
        m_inputBuffers.pop_front();
      }
    }

    if (indexInputBuffer >= 0)
    {
      m_codec->queueInputBuffer(indexInputBuffer, 0, 0, 0,
                                CJNIMediaCodec::BUFFER_FLAG_END_OF_STREAM);
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::LogF(LOGERROR, "queueInputBuffer failed");
      }
      else
      {
        CLog::LogF(LOGDEBUG, "BUFFER_FLAG_END_OF_STREAM send");
      }
    }
    else
      CLog::LogF(LOGWARNING, "invalid index: {}", indexInputBuffer);
  }
}

void CDVDVideoCodecAndroidMediaCodec::InjectExtraData(CJNIMediaFormat& mediaformat)
{
  if (!m_hints.extradata)
    return;

  CLog::LogF(LOGDEBUG, "call");
  size_t size = m_hints.extradata.GetSize();
  void* src_ptr = m_hints.extradata.GetData();
  if (m_bitstream)
  {
    size = m_bitstream->GetExtraSize();
    src_ptr = m_bitstream->GetExtraData();
  }
  if (m_hlgFilter && m_hlgFilter->par_out->extradata_size > 0)
  {
    size = m_hlgFilter->par_out->extradata_size;
    src_ptr = m_hlgFilter->par_out->extradata;
  }
  // Allocate a byte buffer via allocateDirect in java instead of NewDirectByteBuffer,
  // since the latter doesn't allocate storage of its own, and we don't know how long
  // the codec uses the buffer.
  CJNIByteBuffer bytebuffer = CJNIByteBuffer::allocateDirect(size);
  void* dts_ptr = xbmc_jnienv()->GetDirectBufferAddress(bytebuffer.get_raw());
  memcpy(dts_ptr, src_ptr, size);
  // codec will automatically handle buffers as extradata
  // using entries with keys "csd-0", "csd-1", etc.
  mediaformat.setByteBuffer("csd-0", bytebuffer);
}

// Some HLG broadcasts signal an SDR transfer in the SPS and HLG only in an
// alternative transfer characteristics SEI that is not repeated with every
// IRAP picture. Decoders that apply the SEI fall back to SDR at each IRAP,
// which switches the display out of HLG until the next SEI. Rewrite the SPS
// so that it signals HLG as well.
void CDVDVideoCodecAndroidMediaCodec::OpenHlgFilter()
{
  const AVBitStreamFilter* filter = av_bsf_get_by_name("hevc_metadata");
  if (!filter || av_bsf_alloc(filter, &m_hlgFilter) < 0)
    return;

  // The filter gets the same Annex B data as MediaCodec
  const uint8_t* extradata = m_hints.extradata.GetData();
  size_t size = m_hints.extradata.GetSize();
  if (m_bitstream)
  {
    extradata = m_bitstream->GetExtraData();
    size = static_cast<size_t>(m_bitstream->GetExtraSize());
  }

  AVCodecParameters* par = m_hlgFilter->par_in;
  par->codec_id = AV_CODEC_ID_HEVC;
  if (size > 0)
  {
    par->extradata = static_cast<uint8_t*>(av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
    if (par->extradata)
    {
      memcpy(par->extradata, extradata, size);
      par->extradata_size = static_cast<int>(size);
    }
  }

  if ((size > 0 && !par->extradata) ||
      av_opt_set_int(m_hlgFilter, "transfer_characteristics", AVCOL_TRC_ARIB_STD_B67,
                     AV_OPT_SEARCH_CHILDREN) < 0 ||
      av_bsf_init(m_hlgFilter) < 0 || !(m_hlgPacket = av_packet_alloc()))
  {
    CLog::LogF(LOGERROR, "failed to set up the hevc_metadata filter");
    av_bsf_free(&m_hlgFilter);
    return;
  }

  CLog::LogF(LOGDEBUG, "signalling HLG in the HEVC SPS");
}

void CDVDVideoCodecAndroidMediaCodec::FilterHlg(uint8_t*& data, size_t& size)
{
  av_packet_unref(m_hlgPacket);
  if (av_new_packet(m_hlgPacket, static_cast<int>(size)) < 0)
    return;
  memcpy(m_hlgPacket->data, data, size);

  if (av_bsf_send_packet(m_hlgFilter, m_hlgPacket) < 0 ||
      av_bsf_receive_packet(m_hlgFilter, m_hlgPacket) < 0)
  {
    // Pass the packet on unchanged
    av_packet_unref(m_hlgPacket);
    av_bsf_flush(m_hlgFilter);
    return;
  }

  data = m_hlgPacket->data;
  size = m_hlgPacket->size;
}

std::vector<uint8_t> CDVDVideoCodecAndroidMediaCodec::GetHDRStaticMetadata()
{
  std::vector<uint8_t> metadata;
  if (m_hints.masteringMetadata)
  {
    // for more information, see CTA+861.3-A standard document
    static const double MAX_CHROMATICITY = 50000;
    static const double MAX_LUMINANCE = 10000;
    metadata.resize(25, 0);
    uint16_t data[12]{};
    if (m_hints.masteringMetadata->has_primaries)
    {
      data[0] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->display_primaries[0][0]) * MAX_CHROMATICITY + 0.5);
      data[1] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->display_primaries[0][1]) * MAX_CHROMATICITY + 0.5);
      data[2] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->display_primaries[1][0]) * MAX_CHROMATICITY + 0.5);
      data[3] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->display_primaries[1][1]) * MAX_CHROMATICITY + 0.5);
      data[4] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->display_primaries[2][0]) * MAX_CHROMATICITY + 0.5);
      data[5] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->display_primaries[2][1]) * MAX_CHROMATICITY + 0.5);
      data[6] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->white_point[0]) * MAX_CHROMATICITY + 0.5);
      data[7] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->white_point[1]) * MAX_CHROMATICITY + 0.5);
    }
    if (m_hints.masteringMetadata->has_luminance)
    {
      data[8] = static_cast<uint16_t>(av_q2d(m_hints.masteringMetadata->max_luminance) + 0.5);
      data[9] = static_cast<uint16_t>(
          av_q2d(m_hints.masteringMetadata->min_luminance) * MAX_LUMINANCE + 0.5);
    }
    // we can have HDR content that does not provide content light level metadata
    if (m_hints.contentLightMetadata)
    {
      data[10] = static_cast<uint16_t>(m_hints.contentLightMetadata->MaxCLL);
      data[11] = static_cast<uint16_t>(m_hints.contentLightMetadata->MaxFALL);
    }
    memcpy(metadata.data() + 1, data, sizeof(data));
  }
  return metadata;
}

bool CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec(void)
{
  // setup a MediaFormat to match the video content,
  // used by codec during configure
  CJNIMediaFormat mediaformat =
      CJNIMediaFormat::createVideoFormat(m_mime, m_hints.width, m_hints.height);
  mediaformat.setInteger(CJNIMediaFormat::KEY_MAX_INPUT_SIZE, 0);

  if (m_render_surface)
  {
    // Handle rotation
    mediaformat.setInteger(CJNIMediaFormat::KEY_ROTATION, m_hints.orientation);
    mediaformat.setFeatureEnabled(CJNIMediaCodecInfoCodecCapabilities::FEATURE_TunneledPlayback,
                                  m_tunneled);
    if (m_tunneled)
      mediaformat.setInteger(CJNIMediaFormat::KEY_AUDIO_SESSION_ID, m_audioSessionId);
    if (m_needSecureDecoder)
      mediaformat.setFeatureEnabled(CJNIMediaCodecInfoCodecCapabilities::FEATURE_SecurePlayback,
                                    true);
  }

  switch (m_hints.colorRange)
  {
    case AVCOL_RANGE_UNSPECIFIED:
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec Color range: "
                          "AVCOL_RANGE_UNSPECIFIED");
      break;
    case AVCOL_RANGE_MPEG:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_RANGE,
                             CJNIMediaFormat::COLOR_RANGE_LIMITED);
      break;
    case AVCOL_RANGE_JPEG:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_RANGE, CJNIMediaFormat::COLOR_RANGE_FULL);
      break;
    default:
      CLog::Log(LOGWARNING,
                "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec Unhandled Color range: {}",
                m_hints.colorRange);
      break;
  }

  switch (m_hints.colorPrimaries)
  {
    case AVCOL_PRI_UNSPECIFIED:
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec Color primaries: "
                          "AVCOL_PRI_UNSPECIFIED");
      break;
    case AVCOL_PRI_BT709:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_STANDARD,
                             CJNIMediaFormat::COLOR_STANDARD_BT709);
      break;
    case AVCOL_PRI_BT2020:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_STANDARD,
                             CJNIMediaFormat::COLOR_STANDARD_BT2020);
      break;
    default:
      CLog::Log(
          LOGWARNING,
          "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec Unhandled Color primaries: {}",
          m_hints.colorPrimaries);
      break;
  }

  switch (m_hints.colorTransferCharacteristic)
  {
    case AVCOL_TRC_UNSPECIFIED:
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec Transfer "
                          "characteristic: AVCOL_TRC_UNSPECIFIED");
      break;
    case AVCOL_TRC_LINEAR:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_TRANSFER,
                             CJNIMediaFormat::COLOR_TRANSFER_LINEAR);
      break;
    case AVCOL_TRC_BT709:
    case AVCOL_TRC_SMPTE170M:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_TRANSFER,
                             CJNIMediaFormat::COLOR_TRANSFER_SDR_VIDEO);
      break;
    case AVCOL_TRC_SMPTE2084:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_TRANSFER,
                             CJNIMediaFormat::COLOR_TRANSFER_ST2084);
      break;
    case AVCOL_TRC_ARIB_STD_B67:
      mediaformat.setInteger(CJNIMediaFormat::KEY_COLOR_TRANSFER,
                             CJNIMediaFormat::COLOR_TRANSFER_HLG);
      break;
    default:
      CLog::Log(LOGWARNING,
                "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec Unhandled Transfer "
                "characteristic: {}",
                m_hints.colorTransferCharacteristic);
      break;
  }

  std::vector<uint8_t> hdr_static_data = GetHDRStaticMetadata();
  if (!hdr_static_data.empty())
  {
    CJNIByteBuffer bytebuffer = CJNIByteBuffer::allocateDirect(hdr_static_data.size());
    void* dts_ptr = xbmc_jnienv()->GetDirectBufferAddress(bytebuffer.get_raw());
    memcpy(dts_ptr, hdr_static_data.data(), hdr_static_data.size());
    mediaformat.setByteBuffer(CJNIMediaFormat::KEY_HDR_STATIC_INFO, bytebuffer);
  }

  // handle codec extradata
  InjectExtraData(mediaformat);

  if (m_render_surface)
  {
    m_jnivideosurface = m_jnivideoview->getSurface();
    if (!m_jnivideosurface)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec: VideoView getSurface failed!!");
      m_jnivideoview->release();
      m_jnivideoview.reset();
      return false;
    }
    m_formatname += "(S)";
  }
  else
      InitSurfaceTexture();

  // async mode
  m_codec->setCallback(this->CJNIXBMCMediaCodecCallback::get_raw());

  // configure and start the codec.
  // use the MediaFormat that we have setup.
  // use a null MediaCrypto, our content is not encrypted.
  m_codec->configure(mediaformat, m_jnivideosurface,
                     m_crypto ? *m_crypto : CJNIMediaCrypto(jni::jhobject(NULL)), 0);

  if (xbmc_jnienv()->ExceptionCheck())
  {
    xbmc_jnienv()->ExceptionDescribe();
    xbmc_jnienv()->ExceptionClear();
    CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::ConfigureMediaCodec: configure failed");
    return false;
  }
  m_state = MEDIACODEC_STATE_CONFIGURED;

  this->CJNIXBMCMediaCodecCallback::resetGeneration();
  {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_inputBuffers.clear();
    m_outputBuffers.clear();
    m_acceptingCallbacks = true;
  }
  m_codec->start();
  if (xbmc_jnienv()->ExceptionCheck())
  {
    xbmc_jnienv()->ExceptionDescribe();
    xbmc_jnienv()->ExceptionClear();
    Dispose();
    CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec:ConfigureMediaCodec: start failed");
    return false;
  }
  m_state = MEDIACODEC_STATE_FLUSHED;

  // There is no guarantee we'll get an INFO_OUTPUT_FORMAT_CHANGED (up to Android 4.3)
  // Configure the output with defaults
  ConfigureOutputFormat(mediaformat);

  return true;
}

int CDVDVideoCodecAndroidMediaCodec::GetOutputPicture(void)
{
  int rtn = 0;
  int64_t timeout_us = (m_state == MEDIACODEC_STATE_WAIT_ENDOFSTREAM) ? 100000 : 10000;

  if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
    timeout_us = 0;

  ssize_t index{-1};
  int64_t pts{AV_NOPTS_VALUE};
  int flags{0};

  std::unique_lock<std::mutex> lock(m_queueMutex);

  if (m_outputBuffers.empty() && timeout_us > 0)
  {
    m_queueCond.wait_for(lock, std::chrono::microseconds(timeout_us), [this]
                         { return !m_outputBuffers.empty() || m_state == MEDIACODEC_STATE_ERROR; });
  }

  if (m_state == MEDIACODEC_STATE_ERROR)
    return -2;

  if (!m_outputBuffers.empty())
  {
    auto item = std::move(m_outputBuffers.front());
    m_outputBuffers.pop_front();

    if (item.format.has_value())
    {
      // output format changes
      ConfigureOutputFormat(*item.format);
      InjectExtraData(*item.format);
      return 0;
    }

    // output buffer info
    index = item.index;
    pts = item.pts;
    flags = item.flags;
  }

  if (index >= 0)
  {
    m_videobuffer.dts = DVD_NOPTS_VALUE;
    m_videobuffer.pts = DVD_NOPTS_VALUE;
    if (pts != AV_NOPTS_VALUE)
    {
      m_videobuffer.pts = pts;
      m_videobuffer.pts += m_dtsShift;
      if (m_lastPTS >= 0 && pts > m_lastPTS)
        m_OutputDuration += pts - m_lastPTS;
      m_lastPTS = pts;
    }

    lock.unlock();

    if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
    {
      m_codec->releaseOutputBuffer(index, false);
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::Log(
            LOGERROR,
            "CDVDVideoCodecAndroidMediaCodec::GetOutputPicture: releaseOutputBuffer (drop) failed");
      }
      return -2;
    }

    if (flags & CJNIMediaCodec::BUFFER_FLAG_END_OF_STREAM)
    {
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec:: BUFFER_FLAG_END_OF_STREAM");
      m_codec->releaseOutputBuffer(index, false);
      if (xbmc_jnienv()->ExceptionCheck())
      {
        xbmc_jnienv()->ExceptionDescribe();
        xbmc_jnienv()->ExceptionClear();
        CLog::Log(
            LOGERROR,
            "CDVDVideoCodecAndroidMediaCodec::GetOutputPicture: releaseOutputBuffer (eof) failed");
      }
      return -1;
    }

    if (m_videobuffer.videoBuffer)
      m_videobuffer.videoBuffer->Release();

    m_videobuffer.videoBuffer = m_videoBufferPool->Get();
    static_cast<CMediaCodecVideoBuffer*>(m_videobuffer.videoBuffer)
        ->Set(index, m_surfaceTexture, m_frameAvailable, m_jnivideoview);

    rtn = 1;
  }
  else
    rtn = 0;

  return rtn;
}

void CDVDVideoCodecAndroidMediaCodec::ConfigureOutputFormat(CJNIMediaFormat& mediaformat)
{
  int width       = 0;
  int height      = 0;
  int stride      = 0;
  int slice_height= 0;
  int color_format= 0;
  int crop_left   = 0;
  int crop_top    = 0;
  int crop_right  = 0;
  int crop_bottom = 0;
  int disp_width = 0;
  int disp_height = 0;

  if (mediaformat.containsKey(CJNIMediaFormat::KEY_WIDTH))
    width = mediaformat.getInteger(CJNIMediaFormat::KEY_WIDTH);
  if (mediaformat.containsKey(CJNIMediaFormat::KEY_HEIGHT))
    height = mediaformat.getInteger(CJNIMediaFormat::KEY_HEIGHT);
  if (mediaformat.containsKey(CJNIMediaFormat::KEY_COLOR_FORMAT))
    color_format = mediaformat.getInteger(CJNIMediaFormat::KEY_COLOR_FORMAT);
  if (mediaformat.containsKey(CJNIMediaFormat::KEY_STRIDE))
    stride = mediaformat.getInteger(CJNIMediaFormat::KEY_STRIDE);
  if (mediaformat.containsKey(CJNIMediaFormat::KEY_SLICE_HEIGHT))
    slice_height = mediaformat.getInteger(CJNIMediaFormat::KEY_SLICE_HEIGHT);

  // Use the crop keys directly instead of the constants defined in the MediaFormat class.
  // These constants were formally introduced in API 33, but they had already been used
  // directly in previous versions.
  if (mediaformat.containsKey("crop-left"))
    crop_left = mediaformat.getInteger("crop-left");
  if (mediaformat.containsKey("crop-top"))
    crop_top = mediaformat.getInteger("crop-top");
  if (mediaformat.containsKey("crop-right"))
    crop_right = mediaformat.getInteger("crop-right");
  if (mediaformat.containsKey("crop-bottom"))
    crop_bottom = mediaformat.getInteger("crop-bottom");

  // Note: These properties are not documented in the Android SDK but
  // are available in the MediaFormat object.
  // This is how it's done in ffmpeg too.
  if (mediaformat.containsKey("display-width"))
    disp_width = mediaformat.getInteger("display-width");
  if (mediaformat.containsKey("display-height"))
    disp_height = mediaformat.getInteger("display-height");

  if (!crop_right)
    crop_right = width-1;
  if (!crop_bottom)
    crop_bottom = height-1;

  // clear any jni exceptions
  if (xbmc_jnienv()->ExceptionCheck())
    xbmc_jnienv()->ExceptionClear();

  if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
  {
    CLog::Log(LOGDEBUG,
              "CDVDVideoCodecAndroidMediaCodec:: "
              "width({}), height({}), stride({}), slice-height({}), color-format({})",
              width, height, stride, slice_height, color_format);
    CLog::Log(LOGDEBUG,
              "CDVDVideoCodecAndroidMediaCodec:: "
              "crop-left({}), crop-top({}), crop-right({}), crop-bottom({})",
              crop_left, crop_top, crop_right, crop_bottom);

    if (m_render_surface)
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec:: Multi-Surface Rendering");
    else
      CLog::Log(LOGDEBUG, "CDVDVideoCodecAndroidMediaCodec:: Direct Surface Rendering");
  }

  if (crop_right)
    width = crop_right  + 1 - crop_left;
  if (crop_bottom)
    height = crop_bottom + 1 - crop_top;

  m_videobuffer.iDisplayWidth  = m_videobuffer.iWidth  = width;
  m_videobuffer.iDisplayHeight = m_videobuffer.iHeight = height;

  if (disp_width > 0 && disp_height > 0 && !m_hints.forced_aspect)
  {
    m_hints.aspect = static_cast<double>(disp_width) / static_cast<double>(disp_height);
  }

  if (m_hints.aspect > 1.0 && !m_hints.forced_aspect)
  {
    m_videobuffer.iDisplayWidth = static_cast<int>(lrint(m_videobuffer.iHeight * m_hints.aspect));
    if (m_videobuffer.iDisplayWidth > m_videobuffer.iWidth)
    {
      m_videobuffer.iDisplayWidth  = m_videobuffer.iWidth;
      m_videobuffer.iDisplayHeight = static_cast<int>(lrint(m_videobuffer.iWidth / m_hints.aspect));
    }
  }

  m_videobuffer.hdrType = m_hints.hdrType;
  m_videobuffer.color_space = m_hints.colorSpace;
  m_videobuffer.color_primaries = m_hints.colorPrimaries;
  m_videobuffer.color_transfer = m_hints.colorTransferCharacteristic;
}

void CDVDVideoCodecAndroidMediaCodec::CallbackInitSurfaceTexture(void *userdata)
{
  CDVDVideoCodecAndroidMediaCodec *ctx = static_cast<CDVDVideoCodecAndroidMediaCodec*>(userdata);
  ctx->InitSurfaceTexture();
}

void CDVDVideoCodecAndroidMediaCodec::InitSurfaceTexture(void)
{
  if (m_render_surface)
    return;

  // We MUST create the GLES texture on the main thread
  // to match where the valid GLES context is located.
  // It would be nice to move this out of here, we would need
  // to create/fetch/create from g_RenderManager. But g_RenderManager
  // does not know we are using MediaCodec until Configure and we
  // we need m_surfaceTexture valid before then. Chicken, meet Egg.
  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    EGLDisplay eglDisplay = EGL_NO_DISPLAY;
    bool boundTempContext = false;
    if (eglGetCurrentContext() == EGL_NO_CONTEXT)
    {
      if (const auto* winSystem =
              dynamic_cast<const CWinSystemAndroidGLESContext*>(CServiceBroker::GetWinSystem()))
      {
        eglDisplay = winSystem->GetEGLDisplay();
        const EGLContext eglContext = winSystem->GetEGLContext();
        if (eglDisplay != EGL_NO_DISPLAY && eglContext != EGL_NO_CONTEXT)
          boundTempContext =
              eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, eglContext) == EGL_TRUE;
      }
    }

    CMediaCodecSurfaceTexture::FlushPendingDeletes();

    // localize GLuint so we do not spew gles includes in our header
    GLuint texture_id{0};

    glGenTextures(1, &texture_id);
    glBindTexture(  GL_TEXTURE_EXTERNAL_OES, texture_id);
    glTexParameterf(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameterf(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameterf(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameterf(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(  GL_TEXTURE_EXTERNAL_OES, 0);

    if (boundTempContext)
      eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

    auto surfaceTexture = std::make_shared<CJNISurfaceTexture>(texture_id);
    m_surfaceTexture =
        std::make_shared<CMediaCodecSurfaceTexture>(texture_id, std::move(surfaceTexture));
    // hook the surfaceTexture OnFrameAvailable callback
    m_frameAvailable = std::make_shared<CDVDMediaCodecOnFrameAvailable>(m_surfaceTexture);
    m_jnivideosurface = CJNISurface(m_surfaceTexture->GetSurfaceTexture());
  }
  else
  {
    ThreadMessageCallback callbackData;
    callbackData.callback = &CallbackInitSurfaceTexture;
    callbackData.userptr  = (void*)this;

    // wait for it.
    CServiceBroker::GetAppMessenger()->SendMsg(TMSG_CALLBACK, -1, -1,
                                               static_cast<void*>(&callbackData));
  }
}

void CDVDVideoCodecAndroidMediaCodec::ReleaseSurfaceTexture(void)
{
  if (m_render_surface)
    return;

  // it is safe to delete here even though these items
  // were created in the main thread instance
  if (m_jnivideosurface)
  {
    m_jnivideosurface.release();
    xbmc_jnienv()->ExceptionClear();
    m_jnivideosurface = CJNISurface(jni::jhobject(NULL));
  }
  m_frameAvailable.reset();
  m_surfaceTexture.reset();
}

void CDVDVideoCodecAndroidMediaCodec::UpdateFpsDuration()
{
  if (m_hints.fpsrate > 0 && m_hints.fpsscale > 0)
    m_fpsDuration = static_cast<uint32_t>(static_cast<uint64_t>(DVD_TIME_BASE) * m_hints.fpsscale /  m_hints.fpsrate);
  else
    m_fpsDuration = 1;

  m_processInfo.SetVideoFps(static_cast<float>(m_hints.fpsrate) / m_hints.fpsscale);

  CLog::Log(LOGDEBUG,
            "CDVDVideoCodecAndroidMediaCodec::UpdateFpsDuration fpsRate:{} fpsscale:{}, fpsDur:{}",
            m_hints.fpsrate, m_hints.fpsscale, m_fpsDuration);
}

void CDVDVideoCodecAndroidMediaCodec::surfaceChanged(CJNISurfaceHolder holder, int format, int width, int height)
{
}

void CDVDVideoCodecAndroidMediaCodec::surfaceCreated(CJNISurfaceHolder holder)
{
  // A tunneled codec configured again on the new surface gets no input buffers on some HALs, and
  // its stop() hangs later. The player opens a new one, bound to the audio session again.
  if (m_state == MEDIACODEC_STATE_STOPPED && m_tunneled)
  {
    m_tunnelReopen = true;
    return;
  }
  if (m_state == MEDIACODEC_STATE_STOPPED)
  {
    ConfigureMediaCodec();
  }
}

void CDVDVideoCodecAndroidMediaCodec::surfaceDestroyed(CJNISurfaceHolder holder)
{
  if (m_state != MEDIACODEC_STATE_STOPPED && m_state != MEDIACODEC_STATE_UNINITIALIZED)
  {
    {
      std::lock_guard<std::mutex> lock(m_queueMutex);
      m_acceptingCallbacks = false;
      m_inputBuffers.clear();
      m_outputBuffers.clear();
    }
    this->CJNIXBMCMediaCodecCallback::resetGeneration();

    m_state = MEDIACODEC_STATE_STOPPED;
    if (m_jnivideosurface)
      m_jnivideosurface.release();
    m_codec->stop();
    xbmc_jnienv()->ExceptionClear();

    m_queueCond.notify_all();
  }
}

void CDVDVideoCodecAndroidMediaCodec::onInputBufferAvailable(int index)
{
  std::lock_guard<std::mutex> lock(m_queueMutex);
  if (!m_acceptingCallbacks)
    return;
  m_inputBuffers.push_back(index);
  m_queueCond.notify_all();
}

void CDVDVideoCodecAndroidMediaCodec::onOutputBufferAvailable(int index,
                                                              int64_t presentationTimeUs,
                                                              int flags)
{
  std::lock_guard<std::mutex> lock(m_queueMutex);
  if (!m_acceptingCallbacks)
    return;

  // re-inject pending output format
  if (m_pendingOutputFormat.has_value())
  {
    OutputBuffer fmtInfo;
    fmtInfo.format = std::move(m_pendingOutputFormat);
    m_pendingOutputFormat.reset();
    m_outputBuffers.push_back(std::move(fmtInfo));
  }
  m_outputBuffers.push_back({index, presentationTimeUs, flags, std::nullopt});
  m_queueCond.notify_all();
};

void CDVDVideoCodecAndroidMediaCodec::onOutputFormatChanged(CJNIMediaCodec codec,
                                                            CJNIMediaFormat format)
{
  std::lock_guard<std::mutex> lock(m_queueMutex);
  if (!m_acceptingCallbacks)
  {
    m_pendingOutputFormat = std::move(format);
    return;
  }

  m_pendingOutputFormat.reset();
  OutputBuffer info;
  info.format = std::move(format);
  m_outputBuffers.push_back(std::move(info));
  m_queueCond.notify_all();
}

void CDVDVideoCodecAndroidMediaCodec::onError(CJNIMediaCodec codec, CJNIMediaCodecCodecException e)
{
  std::lock_guard<std::mutex> lock(m_queueMutex);
  if (!m_acceptingCallbacks)
    return;

  CLog::Log(LOGERROR,
            "CDVDVideoCodecAndroidMediaCodec::onError: errorCode={}, isTransient={}, "
            "isRecoverable={}, diagnosticInfo={}",
            e.getErrorCode(), e.isTransient(), e.isRecoverable(), e.getDiagnosticInfo());

  m_state = MEDIACODEC_STATE_ERROR;
  m_queueCond.notify_all();
}

void CDVDVideoCodecAndroidMediaCodec::onStartError()
{
  std::lock_guard<std::mutex> lock(m_queueMutex);
  if (!m_acceptingCallbacks)
    return;

  CLog::Log(LOGERROR, "CDVDVideoCodecAndroidMediaCodec::onStartError: start failed after flush");
  m_state = MEDIACODEC_STATE_ERROR;
  m_acceptingCallbacks = false;
  m_queueCond.notify_all();
}
