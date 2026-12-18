/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDStreamInfo.h"
#include "DVDVideoCodec.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "threads/SingleLock.h"
#include "threads/Thread.h"
#include "utils/Geometry.h"

#include "platform/android/activity/JNIXBMCMediaCodecCallback.h"
#include "platform/android/activity/JNIXBMCVideoView.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <androidjni/Surface.h>

class CJNISurface;
struct AVBSFContext;
struct AVPacket;
class CJNISurfaceTexture;
class CJNIMediaCodec;
class CJNIMediaCodecCodecException;
class CJNIMediaCrypto;
class CJNIMediaFormat;
class CDVDMediaCodecOnFrameAvailable;
class CJNIByteBuffer;
class CBitstreamConverter;

struct mpeg2_sequence;

class CMediaCodecVideoBufferPool;

class CMediaCodecSurfaceTexture
{
public:
  CMediaCodecSurfaceTexture(unsigned int textureId,
                            std::shared_ptr<CJNISurfaceTexture> surfaceTexture);
  ~CMediaCodecSurfaceTexture();

  CMediaCodecSurfaceTexture(const CMediaCodecSurfaceTexture&) = delete;
  CMediaCodecSurfaceTexture& operator=(const CMediaCodecSurfaceTexture&) = delete;

  unsigned int GetTextureId() const { return m_textureId; }
  CJNISurfaceTexture& GetSurfaceTexture() const { return *m_surfaceTexture; }

  static void FlushPendingDeletes();

private:
  unsigned int m_textureId{0};
  std::shared_ptr<CJNISurfaceTexture> m_surfaceTexture;
};

class CMediaCodecVideoBuffer : public CVideoBuffer
{
public:
  CMediaCodecVideoBuffer(int id) : CVideoBuffer(id) {}
  ~CMediaCodecVideoBuffer() override = default;

  void Set(int internalId,
           std::shared_ptr<CMediaCodecSurfaceTexture> surfaceTexture,
           std::shared_ptr<CDVDMediaCodecOnFrameAvailable> frameAvailable,
           std::shared_ptr<jni::CJNIXBMCVideoView> videoView);
  void Reset(std::shared_ptr<CMediaCodecSurfaceTexture>& surfaceTexture,
             std::shared_ptr<CDVDMediaCodecOnFrameAvailable>& frameAvailable,
             std::shared_ptr<jni::CJNIXBMCVideoView>& videoView);

  // meat and potatoes
  bool WaitForFrame(int millis);
  // MediaCodec related
  void ReleaseOutputBuffer(bool render,
                           int64_t displayTime,
                           CMediaCodecVideoBufferPool* pool = nullptr);
  // MediaCodec took the output buffer back without it being released
  void InvalidateOutputBuffer() { m_bufferId = -1; }
  // SurfaceTexture released
  int GetBufferId() const;
  int GetTextureId() const;
  const std::shared_ptr<CMediaCodecSurfaceTexture>& GetSurfaceTexture() const
  {
    return m_surfacetexture;
  }
  void GetTransformMatrix(float* textureMatrix);
  void UpdateTexImage();
  void RenderUpdate(const CRect& DestRect, int64_t displayTime);
  bool HasSurfaceTexture() const { return m_surfacetexture.operator bool(); }

private:
  int m_bufferId = -1;
  // shared_ptr bits, shared between
  // CDVDVideoCodecAndroidMediaCodec and CRendererMediaCodec.
  std::shared_ptr<CMediaCodecSurfaceTexture> m_surfacetexture;
  std::shared_ptr<CDVDMediaCodecOnFrameAvailable> m_frameready;
  std::shared_ptr<jni::CJNIXBMCVideoView> m_videoview;
};

class CMediaCodecVideoBufferPool : public IVideoBufferPool
{
public:
  CMediaCodecVideoBufferPool(std::shared_ptr<CJNIMediaCodec> mediaCodec)
    : m_codec(std::move(mediaCodec))
  {
  }

  ~CMediaCodecVideoBufferPool() override;

  CVideoBuffer* Get() override;
  void Return(int id) override;

  std::shared_ptr<CJNIMediaCodec> GetMediaCodec();
  void ResetMediaCodec();
  void ReleaseMediaCodecBuffers();
  void InvalidateMediaCodecBuffers();
  // Held while an output buffer is released and while MediaCodec is flushed
  CCriticalSection& GetCriticalSection() { return m_criticalSection; }

private:
  CCriticalSection m_criticalSection;
  std::shared_ptr<CJNIMediaCodec> m_codec;

  std::vector<CMediaCodecVideoBuffer*> m_videoBuffers;
  std::vector<int> m_freeBuffers;
};

class CDVDVideoCodecAndroidMediaCodec : public CDVDVideoCodec,
                                        public CJNISurfaceHolderCallback,
                                        public jni::CJNIXBMCMediaCodecCallback
{
public:
  CDVDVideoCodecAndroidMediaCodec(CProcessInfo& processInfo, bool surface_render = false);
  ~CDVDVideoCodecAndroidMediaCodec() override;

  // registration
  static std::unique_ptr<CDVDVideoCodec> Create(CProcessInfo& processInfo);
  static bool Register();

  // required overrides
  bool Open(CDVDStreamInfo& hints, CDVDCodecOptions& options) override;
  bool AddData(const DemuxPacket& packet) override;
  void Reset() override;
  bool Reconfigure(CDVDStreamInfo& hints) override;
  VCReturn GetPicture(VideoPicture* pVideoPicture) override;
  const char* GetName() override { return m_formatname.c_str(); }
  void SetCodecControl(int flags) override;
  void SetPlayerClock(CDVDClock* clock) override { m_playerClock = clock; }
  unsigned GetAllowedReferences() override;
  void Reopen() override;

protected:
  void Dispose();
  void SignalEndOfStream();
  void InjectExtraData(CJNIMediaFormat& mediaformat);
  void OpenHlgFilter();
  void FilterHlg(uint8_t*& data, size_t& size);
  std::vector<uint8_t> GetHDRStaticMetadata();
  bool ConfigureMediaCodec(void);
  int GetOutputPicture(void);
  void ConfigureOutputFormat(CJNIMediaFormat& mediaformat);
  void UpdateFpsDuration();
  VCReturn GetTunnelPicture(VideoPicture* pVideoPicture);
  double TunnelVideoDelay();

  // surface handling functions
  static void CallbackInitSurfaceTexture(void*);
  void InitSurfaceTexture(void);
  void ReleaseSurfaceTexture(void);

  CDVDStreamInfo m_hints;
  std::string m_mime;
  std::string m_codecname;
  std::string m_formatname;
  bool m_opened = false;
  bool m_needSecureDecoder = false;
  int m_codecControlFlags;
  std::atomic<int> m_state{0};

  std::shared_ptr<jni::CJNIXBMCVideoView> m_jnivideoview;
  CJNISurface m_jnivideosurface;
  std::shared_ptr<CJNIMediaCodec> m_codec;
  CJNIMediaCrypto* m_crypto = nullptr;
  std::shared_ptr<CMediaCodecSurfaceTexture> m_surfaceTexture;
  std::shared_ptr<CDVDMediaCodecOnFrameAvailable> m_frameAvailable;
  std::shared_ptr<CMediaCodecVideoBufferPool> m_videoBufferPool;

  uint32_t m_OutputDuration = 0, m_fpsDuration = 0;
  int64_t m_lastPTS = -1;
  int64_t m_invalidPTSValue = 0;
  double m_dtsShift = DVD_NOPTS_VALUE;

  static std::atomic<bool> m_InstanceGuard;

  std::unique_ptr<CBitstreamConverter> m_bitstream;
  AVBSFContext* m_hlgFilter = nullptr;
  AVPacket* m_hlgPacket = nullptr;
  VideoPicture m_videobuffer;

  bool m_render_surface;
  mpeg2_sequence* m_mpeg2_sequence = nullptr;
  bool m_useDTSforPTS = false;

  // tunneled playback: frames are rendered by the codec, synchronized to the audio session
  CDVDStreamInfo m_openHints;
  CDVDCodecOptions m_openOptions;
  bool m_tunnelSupported = false;
  bool m_tunneled = false;
  std::atomic<bool> m_tunnelReopen{false};
  bool m_tunnelDisabled = false;
  int m_audioSessionId = 0;
  int64_t m_tunnelNoAudioSince = 0;
  double m_tunnelLastPts = DVD_NOPTS_VALUE;
  std::multiset<double> m_tunnelPts;
  std::multiset<double> m_tunnelDropPts;
  int64_t m_tunnelLastInput = 0;
  bool m_tunnelShown = false;
  bool m_tunnelPaced = false;
  CDVDClock* m_playerClock = nullptr; // set by VideoPlayerVideo, outlives the codec
  int64_t m_tunnelPrevCall = 0;

  // CJNISurfaceHolderCallback interface
public:
  void surfaceChanged(CJNISurfaceHolder holder, int format, int width, int height) override;
  void surfaceCreated(CJNISurfaceHolder holder) override;
  void surfaceDestroyed(CJNISurfaceHolder holder) override;

  // async mode
  void onInputBufferAvailable(int index) override;
  void onOutputBufferAvailable(int index, int64_t presentationTimeUs, int flags) override;
  void onOutputFormatChanged(CJNIMediaCodec codec, CJNIMediaFormat format) override;
  void onError(CJNIMediaCodec codec, CJNIMediaCodecCodecException e) override;
  void onStartError() override;

private:
  bool m_acceptingCallbacks{false};
  std::mutex m_queueMutex;
  std::condition_variable m_queueCond;

  std::deque<int> m_inputBuffers;

  struct OutputBuffer
  {
    ssize_t index{-1};
    int64_t pts{AV_NOPTS_VALUE};
    int flags{0};
    std::optional<CJNIMediaFormat> format;
  };

  std::deque<OutputBuffer> m_outputBuffers;
  std::optional<CJNIMediaFormat> m_pendingOutputFormat;
};
