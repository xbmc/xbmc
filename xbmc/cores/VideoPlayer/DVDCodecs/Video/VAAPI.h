/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDVideoCodec.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoSettings.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/SharedSection.h"
#include "threads/Thread.h"
#include "utils/ActorProtocol.h"
#include "utils/Geometry.h"

#include "platform/linux/sse4/DllLibSSE4.h"

#include <atomic>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <va/va.h>

extern "C"
{
#include <libavfilter/avfilter.h>
#include <libavutil/avutil.h>
#include <libavutil/pixfmt.h>
}

using namespace Actor;

class CProcessInfo;

#define FULLHD_WIDTH                       1920

namespace VAAPI
{

void VaErrorCallback(void *user_context, const char *message);
void VaInfoCallback(void *user_context, const char *message);

//-----------------------------------------------------------------------------
// VAAPI data structs
//-----------------------------------------------------------------------------

class CDecoder;

/**
 * Buffer statistics used to control number of frames in queue
 */

class CVaapiBufferStats
{
public:
  uint16_t decodedPics{};
  uint16_t processedPics{};
  uint16_t renderPics{};
  uint64_t latency{}; // time decoder has waited for a frame, ideally there is no latency
  int codecFlags{};
  bool canSkipDeint{};
  int processCmd{};
  bool isVpp{};

  void IncDecoded()
  {
    std::unique_lock l(m_sec);
    decodedPics++;
  }
  void DecDecoded()
  {
    std::unique_lock l(m_sec);
    decodedPics--;
  }
  void IncProcessed()
  {
    std::unique_lock l(m_sec);
    processedPics++;
  }
  void DecProcessed()
  {
    std::unique_lock l(m_sec);
    processedPics--;
  }
  void IncRender()
  {
    std::unique_lock l(m_sec);
    renderPics++;
  }
  void DecRender()
  {
    std::unique_lock l(m_sec);
    renderPics--;
  }
  void Reset()
  {
    std::unique_lock l(m_sec);
    decodedPics = 0;
    processedPics = 0;
    renderPics = 0;
    latency = 0;
    codecFlags = 0;
    canSkipDeint = false;
    processCmd = 0;
    isVpp = false;
  }
  void Get(uint16_t& decoded, uint16_t& processed, uint16_t& render, bool& vpp)
  {
    std::unique_lock l(m_sec);
    decoded = decodedPics, processed = processedPics, render = renderPics;
    vpp = isVpp;
  }
  void SetParams(uint64_t time, int flags)
  {
    std::unique_lock l(m_sec);
    latency = time;
    codecFlags = flags;
  }
  void GetParams(uint64_t& lat, int& flags)
  {
    std::unique_lock l(m_sec);
    lat = latency;
    flags = codecFlags;
  }
  void SetCmd(int cmd)
  {
    std::unique_lock l(m_sec);
    processCmd = cmd;
  }
  void GetCmd(int& cmd)
  {
    std::unique_lock l(m_sec);
    cmd = processCmd;
    processCmd = 0;
  }
  void SetCanSkipDeint(bool canSkip)
  {
    std::unique_lock l(m_sec);
    canSkipDeint = canSkip;
  }
  bool CanSkipDeint()
  {
    std::unique_lock l(m_sec);
    if (canSkipDeint)
      return true;
    else
      return false;
  }
  void SetVpp(bool vpp)
  {
    std::unique_lock l(m_sec);
    isVpp = vpp;
  }

private:
  CCriticalSection m_sec;
};

/**
 *  CVaapiConfig holds all configuration parameters needed by vaapi
 *  The structure is sent to the internal classes CMixer and COutput
 *  for init.
 */

class CVideoSurfaces;
class CVAAPIContext;

struct CVaapiDeintLabelGate
{
  std::mutex mutex;
  bool open{true};
};

struct CVaapiConfig
{
  int surfaceWidth;
  int surfaceHeight;
  int vidWidth;
  int vidHeight;
  int outWidth;
  int outHeight;
  AVRational aspect;
  VAConfigID configId;
  CVaapiBufferStats *stats;
  int upscale;
  CVideoSurfaces *videoSurfaces;
  uint32_t maxReferences;
  CVAAPIContext *context;
  VADisplay dpy;
  VAProfile profile;
  VAConfigAttrib attrib;
  CProcessInfo* processInfo;
  int bitDepth;
  // VA fourcc requested for the surface pool. Carried through to processed
  // pictures so the renderer can pick its sampling path per-fourcc without
  // re-inspecting the surface.
  std::int32_t pixelFormat{};
  // VPP output size. 0/0 disables scaling.
  int scaleWidth{};
  int scaleHeight{};
  // unique per CDecoder, to tell its draw sizes from those of other videos
  unsigned int decoderId{};
  // owned by CDecoder; a plain pointer as the config is passed as a raw message payload
  CVaapiDeintLabelGate* deintLabelGate{nullptr};
};

/**
 * Holds a decoded frame
 * Input to COutput for further processing
 */
struct CVaapiDecodedPicture
{
  CVaapiDecodedPicture() = default;
  CVaapiDecodedPicture(const CVaapiDecodedPicture &rhs)
  {
    *this = rhs;
  }
  CVaapiDecodedPicture& operator=(const CVaapiDecodedPicture& rhs)
  {
    DVDPic.SetParams(rhs.DVDPic);
    videoSurface = rhs.videoSurface;
    index = rhs.index;
    return *this;
  };
  VideoPicture DVDPic;
  VASurfaceID videoSurface;
  int index;
};

/**
 * Frame after having been processed by vpp
 */
class CPostproc;
struct CVaapiProcessedPicture
{
  CVaapiProcessedPicture() = default;
  CVaapiProcessedPicture(const CVaapiProcessedPicture &rhs)
  {
    *this = rhs;
  }
  CVaapiProcessedPicture& operator=(const CVaapiProcessedPicture& rhs)
  {
    DVDPic.SetParams(rhs.DVDPic);
    videoSurface = rhs.videoSurface;
    frame = rhs.frame;
    id = rhs.id;
    source = rhs.source;
    crop = rhs.crop;
    fourcc = rhs.fourcc;
    outWidth = rhs.outWidth;
    outHeight = rhs.outHeight;
    return *this;
  };

  VideoPicture DVDPic;
  VASurfaceID videoSurface;
  AVFrame *frame;
  int id;
  CPostproc *source = nullptr;
  bool crop = false;
  // VA fourcc of the underlying surface. Set by CVppPostproc to its output format,
  // else by COutput from CVaapiConfig::pixelFormat.
  std::int32_t fourcc{};
  // Actual output surface size. 0/0 uses the decoded picture size.
  unsigned int outWidth{0};
  unsigned int outHeight{0};
};

class CVaapiRenderPicture : public CVideoBuffer
{
public:
  explicit CVaapiRenderPicture(int id) : CVideoBuffer(id) { }
  void GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES]) override;
  void GetStrides(int(&strides)[YuvImage::MAX_PLANES]) override;
  VideoPicture DVDPic;
  CVaapiProcessedPicture procPic;
  AVFrame *avFrame = nullptr;
  unsigned int decoderId{0};

  bool valid = false;
  VADisplay vadsp;
};

//-----------------------------------------------------------------------------
// Output
//-----------------------------------------------------------------------------

class COutputControlProtocol : public Protocol
{
public:
  COutputControlProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    INIT,
    FLUSH,
    DRAIN,
    PRECLEANUP,
    TIMEOUT,
    // Scale target changed (display mode or picture geometry); payload is SScaleTarget.
    SETSCALETARGET,
  };
  enum InSignal
  {
    ACC,
    ERROR,
    STATS,
    DRAINED,
  };
};

// Payload for SETSCALETARGET.
struct SScaleTarget
{
  int width;
  int height;
};

class COutputDataProtocol : public Protocol
{
public:
  COutputDataProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    NEWFRAME = 0,
    RETURNPIC,
    RETURNPROCPIC,
  };
  enum InSignal
  {
    PICTURE,
  };
};

struct SDiMethods
{
  EINTERLACEMETHOD diMethods[8];
  int numDiMethods;
};

/**
 * COutput is embedded in CDecoder and embeds vpp
 * The class has its own OpenGl context which is shared with render thread
 * COutput generated ready to render textures and passes them back to
 * CDecoder
 */

class CDecoder;
class CPostproc;
class CVaapiBufferPool;

class COutput : private CThread
{
public:
  COutput(CDecoder &decoder, CEvent *inMsgEvent);
  ~COutput() override;
  void Start();
  void Dispose(bool force = false);
  COutputControlProtocol m_controlPort;
  COutputDataProtocol m_dataPort;
protected:
  void OnStartup() override;
  void OnExit() override;
  void Process() override;
  void StateMachine(int signal, Protocol *port, Message *msg);
  bool HasWork();
  bool DrainStep();
  bool PreferPP();
  void InitCycle();
  CVaapiRenderPicture* ProcessPicture(CVaapiProcessedPicture &pic);
  void QueueReturnPicture(CVaapiRenderPicture *pic);
  void ProcessReturnPicture(CVaapiRenderPicture *pic);
  void ProcessReturnProcPicture(int id);
  void ProcessSyncPicture();
  void ReleaseProcessedPicture(CVaapiProcessedPicture &pic);
  void ReleaseOutstandingPictures();
  bool WantsHwScaling() const;
  bool IsHwScalingBlocked();
  bool Init();
  bool Uninit();
  void Flush();
  void EnsureBufferPool();
  void ReleaseBufferPool(bool precleanup = false);
  void ReadyForDisposal(CPostproc *pp);
  CEvent m_outMsgEvent;
  CEvent *m_inMsgEvent;
  int m_state;
  bool m_bStateMachineSelfTrigger;
  bool m_draining = false;
  bool m_drainActive = false;
  int m_drainRequests = 0;
  CDecoder &m_vaapi;

  // extended state variables for state machine
  std::chrono::milliseconds m_extTimeout = std::chrono::milliseconds::zero();
  /// \brief Whether at least one interlaced frame was encountered in the video stream (indicating that more interlaced frames could potentially follow)
  bool m_seenInterlaced;
  CVaapiConfig m_config;
  std::shared_ptr<CVaapiBufferPool> m_bufferPool;
  CVaapiDecodedPicture m_currentPicture;
  CPostproc *m_pp;
  std::list<std::shared_ptr<CPostproc>> m_discardedPostprocs;
  SDiMethods m_diMethods;
  bool m_scaleTargetChanged{false};
  bool m_hwScalingSuppressed{false};
  bool m_hwScalingRetryPending{false};
  CPostproc* m_hwScalingRetryDiscardedPp{nullptr};
};

//-----------------------------------------------------------------------------
// VAAPI Video Surface states
//-----------------------------------------------------------------------------

class CVideoSurfaces
{
public:
  void AddSurface(VASurfaceID surf);
  void ClearReference(VASurfaceID surf);
  bool MarkRender(VASurfaceID surf);
  void ClearRender(VASurfaceID surf);
  bool IsValid(VASurfaceID surf);
  VASurfaceID GetFree(VASurfaceID surf);
  VASurfaceID GetAtIndex(int idx);
  VASurfaceID RemoveNext(bool skiprender = false);
  void Reset();
  int Size();
  bool HasFree();
  bool HasRefs();
  int NumFree();
protected:
  std::map<VASurfaceID, int> m_state;
  std::list<VASurfaceID> m_freeSurfaces;
  CCriticalSection m_section;
};

//-----------------------------------------------------------------------------
// VAAPI decoder
//-----------------------------------------------------------------------------

class CVAAPIContext
{
public:
  static bool EnsureContext(CVAAPIContext **ctx, CDecoder *decoder);
  void Release(CDecoder *decoder);
  VADisplay GetDisplay();
  bool SupportsProfile(VAProfile profile);
  VAConfigAttrib GetAttrib(VAProfile profile);
  VAConfigID CreateConfig(VAProfile profile, VAConfigAttrib attrib);
  static void FFReleaseBuffer(void *opaque, uint8_t *data);
private:
  CVAAPIContext();
  void SetVaDisplayForSystem();
  bool CreateContext();
  void QueryCaps();
  bool CheckSuccess(VAStatus status, const std::string& function);
  bool IsValidDecoder(CDecoder *decoder);
  void SetValidDRMVaDisplayFromRenderNode();
  static CVAAPIContext *m_context;
  static CCriticalSection m_section;
  VADisplay m_display = NULL;
  // Diagnostics-only: nothing branches on this value (see Release()) --
  // logged on change to make decoder-lifecycle issues visible.
  int m_refCount;
  int m_profileCount;
  VAProfile *m_profiles;
  std::vector<CDecoder*> m_decoders;
  int m_renderNodeFD{-1};
};

//-----------------------------------------------------------------------------
// Importable surface formats
//-----------------------------------------------------------------------------

// Pairing of a VA fourcc, its VA_RT_FORMAT_* (used for surface-creation probe),
// and the matching ffmpeg AVPixelFormat. Single source of truth: the probe
// iterates this table, the caller queries it by AVPixelFormat. Future fourcc
// support is added by extending the table; both directions stay in sync.
struct VaFormatEntry
{
  std::uint32_t vaFourcc;
  unsigned vaRtFormat;
  AVPixelFormat pixFmt;
};

inline constexpr VaFormatEntry kVaFormatTable[] = {
    {VA_FOURCC_NV12, VA_RT_FORMAT_YUV420, AV_PIX_FMT_NV12},
    {VA_FOURCC_P010, VA_RT_FORMAT_YUV420_10BPP, AV_PIX_FMT_P010},
#if defined(HAS_GLES)
    // The GL renderer samples every surface as NV12 and has no shader for the
    // 12-bit 4:2:0 / packed 4:2:2 / packed 4:4:4 layouts, so those are GLES-only.
    {VA_FOURCC_P012, VA_RT_FORMAT_YUV420_12, AV_PIX_FMT_P012},
    {VA_FOURCC_P016, VA_RT_FORMAT_YUV420_12, AV_PIX_FMT_P016},
    {VA_FOURCC_Y210, VA_RT_FORMAT_YUV422_10, AV_PIX_FMT_Y210},
    {VA_FOURCC_Y212, VA_RT_FORMAT_YUV422_12, AV_PIX_FMT_Y212},
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 45, 100)
    {VA_FOURCC_Y216, VA_RT_FORMAT_YUV422_12, AV_PIX_FMT_Y216},
#endif
    {VA_FOURCC_AYUV, VA_RT_FORMAT_YUV444, AV_PIX_FMT_VUYA},
    {VA_FOURCC_XYUV, VA_RT_FORMAT_YUV444, AV_PIX_FMT_VUYX},
    {VA_FOURCC_Y410, VA_RT_FORMAT_YUV444_10, AV_PIX_FMT_XV30},
    {VA_FOURCC_Y412, VA_RT_FORMAT_YUV444_12, AV_PIX_FMT_XV36},
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 46, 100)
    {VA_FOURCC_Y416, VA_RT_FORMAT_YUV444_12, AV_PIX_FMT_XV48},
#endif
#endif
};

/*!
 * \brief Tracks which VA surface formats the EGL interop layer can import.
 *
 * Caller-facing API uses AVPixelFormat (ffmpeg currency), matching the
 * vocabulary used elsewhere in Kodi's codec and renderer code. Internally
 * the AVPixelFormat is mapped to its VA fourcc via kVaFormatTable.
 *
 * Populated at startup by the probe layer (CVaapi2Texture::TestInteropFormats),
 * which iterates kVaFormatTable and Adds each fourcc that passes a round-trip
 * import test. Queried by the decoder when picking a VA profile.
 */
class CCapabilities
{
public:
  /*!
   * \brief Mark the given pixel format as importable on this system.
   * \param pixFmt ffmpeg pixel format whose corresponding VA fourcc the
   *               EGL interop layer was able to import.
   * \note Silently ignores formats not present in kVaFormatTable.
   */
  void Add(AVPixelFormat pixFmt);

  /*!
   * \brief Test whether a pixel format is importable on this system.
   * \param pixFmt ffmpeg pixel format to query.
   * \return true if the matching VA fourcc has been Added.
   */
  bool Supports(AVPixelFormat pixFmt) const;

  /*!
   * \brief Render the populated set as a human-readable string for logging.
   * \return Comma-separated list of ffmpeg pixel format names.
   */
  std::string ToString() const;

private:
  std::set<AVPixelFormat> m_pixFmts;
};

//-----------------------------------------------------------------------------
// Interface into windowing
//-----------------------------------------------------------------------------

class IVaapiWinSystem
{
public:
  virtual ~IVaapiWinSystem() = default;

  virtual VADisplay GetVADisplay() = 0;
  virtual void* GetEGLDisplay() { return nullptr; }
};

//-----------------------------------------------------------------------------
// VAAPI main class
//-----------------------------------------------------------------------------

class CDecoder : public IHardwareDecoder
{
   friend class CVaapiBufferPool;

public:
  explicit CDecoder(CProcessInfo& processInfo);
  ~CDecoder() override;

  bool Open (AVCodecContext* avctx, AVCodecContext* mainctx, const enum AVPixelFormat) override;
  bool Reuse(AVCodecContext* avctx, const enum AVPixelFormat fmt) override;
  CDVDVideoCodec::VCReturn Decode (AVCodecContext* avctx, AVFrame* frame) override;
  bool GetPicture(AVCodecContext* avctx, VideoPicture* picture) override;
  void Reset() override;
  virtual void Close();
  long Release() override;
  bool CanSkipDeint() override;
  unsigned GetAllowedReferences() override { return 4; }

  CDVDVideoCodec::VCReturn Check(AVCodecContext* avctx) override;
  const std::string Name() override { return "vaapi"; }
  void SetCodecControl(int flags) override;

  void FFReleaseBuffer(uint8_t *data);
  static int FFGetBuffer(AVCodecContext *avctx, AVFrame *pic, int flags);

  static IHardwareDecoder* Create(CDVDStreamInfo &hint, CProcessInfo &processInfo, AVPixelFormat fmt);
  static void Register(IVaapiWinSystem *winSystem, bool deepColor);

  // Importable surface caps. Populated by the renderer probe before
  // CDecoder::Register runs; read by CDecoder::Open profile dispatch.
  static CCapabilities& GetCaps() { return m_capFormats; }

  static IVaapiWinSystem* m_pWinSystem;

protected:
  void SetWidthHeight(int width, int height);
  bool ConfigVAAPI();

  // Returns the VPP scaling target (width, height), or 0/0 if disabled. This is the size
  // the renderer draws the frame at, or before it has, a fit of initialAspect to the screen.
  std::pair<int, int> GetScaleTarget() const;
  // Display aspect by the player's rule: a forced stream aspect wins over frame SAR.
  double GetInitialAspect(AVRational sar, int width, int height) const;
  void UpdateScaleTarget();

  bool CheckStatus(VAStatus vdp_st, int line);
  void FiniVAAPIOutput(bool force = false);
  void ReturnRenderPicture(CVaapiRenderPicture *renderPic);
  long ReleasePicReference();
  bool CheckSuccess(VAStatus status, const std::string& function);
  void DrainPostproc();

  enum EDisplayState
  { VAAPI_OPEN
  , VAAPI_RESET
  , VAAPI_LOST
  , VAAPI_ERROR
  } m_DisplayState;
  CCriticalSection m_DecoderSection;
  CEvent m_DisplayEvent;
  int m_ErrorCount;

  bool m_vaapiConfigured;
  CVaapiDeintLabelGate m_deintLabelGate;
  CVaapiConfig  m_vaapiConfig;
  CVideoSurfaces m_videoSurfaces;
  int m_getBufferError;

  // Video thread only
  double m_initialAspect{0.0};
  CDataCacheCore::VideoDrawSize m_drawSize;
  bool m_hwScalingEnabled{false};

  COutput m_vaapiOutput;
  CVaapiBufferStats m_bufferStats;
  CEvent m_inMsgEvent;
  CVaapiRenderPicture *m_presentPicture = nullptr;

  int m_codecControl;
  bool m_drainFlushed = false; //!< postproc was asked to release its pictures for the ongoing drain
  int m_drainsPending = 0;
  CProcessInfo& m_processInfo;

  static CCapabilities m_capFormats;
  static bool m_nvdecDriver;

private:
  struct AVBufferRefDeleter
  {
    void operator()(AVBufferRef* p) const;
  };

  std::unique_ptr<AVBufferRef, AVBufferRefDeleter> m_deviceRef;
  std::unique_ptr<AVBufferRef, AVBufferRefDeleter> m_framesRef;
  AVPixelFormat m_swFormat{AV_PIX_FMT_NONE};
  int m_profile{AV_PROFILE_UNKNOWN};
  int m_refs{0};
};

//-----------------------------------------------------------------------------
// Postprocessing
//-----------------------------------------------------------------------------

/**
 *  Base class
 */
typedef void (COutput::*ReadyToDispose)(CPostproc *pool);
class CPostproc
{
public:
  virtual ~CPostproc() = default;
  virtual bool PreInit(CVaapiConfig &config, SDiMethods *methods = NULL) = 0;
  virtual bool Init(EINTERLACEMETHOD method) = 0;
  virtual bool AddPicture(CVaapiDecodedPicture &inPic) = 0;
  virtual bool Filter(CVaapiProcessedPicture &outPic) = 0;
  virtual void ClearRef(CVaapiProcessedPicture &pic) = 0;
  virtual void Flush() = 0;
  virtual bool UpdateDeintMethod(EINTERLACEMETHOD method) = 0;
  /*!
   * \brief Make the postproc release the pictures it holds back for later use (e.g. as
   *        reference), as no further picture will arrive for now.
   * \return true if Filter() may return pictures now
   */
  virtual bool Drain() { return false; }
  virtual bool DrainBlocked() const { return false; }
  virtual bool DoesSync() = 0;
  virtual bool WantsPic() {return true;}
  virtual bool IsHwScaling() const { return false; }
  virtual bool UseVideoSurface() = 0;
  virtual void Discard(COutput* output, ReadyToDispose cb) { (output->*cb)(this); }

protected:
  CVaapiConfig m_config;
  int m_step;
};

/**
 *  skip post processing
 */
class CSkipPostproc : public CPostproc
{
public:
  bool PreInit(CVaapiConfig &config, SDiMethods *methods = NULL) override;
  bool Init(EINTERLACEMETHOD method) override;
  bool AddPicture(CVaapiDecodedPicture &inPic) override;
  bool Filter(CVaapiProcessedPicture &outPic) override;
  void ClearRef(CVaapiProcessedPicture &pic) override;
  void Flush() override;
  bool UpdateDeintMethod(EINTERLACEMETHOD method) override;
  bool DoesSync() override;
  bool UseVideoSurface() override;
  void Discard(COutput *output, ReadyToDispose cb) override;
protected:
  CVaapiDecodedPicture m_pic;
  ReadyToDispose m_cbDispose = nullptr;
  COutput *m_pOut;
  int m_refsToSurfaces = 0;
};

/**
 *  VAAPI post processing
 */
class CVppPostproc : public CPostproc
{
public:
  CVppPostproc();
  ~CVppPostproc() override;
  bool PreInit(CVaapiConfig &config, SDiMethods *methods = NULL) override;
  bool Init(EINTERLACEMETHOD method) override;
  bool AddPicture(CVaapiDecodedPicture &inPic) override;
  bool Filter(CVaapiProcessedPicture &outPic) override;
  void ClearRef(CVaapiProcessedPicture &pic) override;
  void Flush() override;
  bool UpdateDeintMethod(EINTERLACEMETHOD method) override;
  bool Drain() override;
  bool DrainBlocked() const override { return m_drainBlocked; }
  bool DoesSync() override;
  bool IsHwScaling() const override { return m_scalingRequested; }
  bool WantsPic() override;
  bool UseVideoSurface() override;
  void Discard(COutput *output, ReadyToDispose cb) override;
protected:
  bool CheckSuccess(VAStatus status, const std::string& function);
  void Dispose();
  void Advance();
  VAConfigID m_configId = VA_INVALID_ID;
  VAContextID m_contextId = VA_INVALID_ID;
  CVideoSurfaces m_videoSurfaces;
  std::deque<CVaapiDecodedPicture> m_decodedPics;
  VABufferID m_filter = VA_INVALID_ID;
  int m_forwardRefs, m_backwardRefs;
  int m_currentIdx = 0;
  int m_frameCount = 0;
  int m_lastOutIdx = -1;
  int m_drainIdx = -1;
  bool m_drainBlocked = false;
  EINTERLACEMETHOD m_vppMethod;
  // Output surface size used by the VPP pipeline.
  int m_scaleWidth{0};
  int m_scaleHeight{0};
  bool m_scalingRequested{false};
  // The driver takes CICP code points for both VPP input and output.
  bool m_explicitColorStandard{false};
  // VA_FILTER_SCALING_* flags for the scaling VPP, read from settings in PreInit.
  unsigned int m_scalingFilterFlags{VA_FILTER_SCALING_DEFAULT};
  std::int32_t m_outFourcc{0};
  ReadyToDispose m_cbDispose = nullptr;
  COutput *m_pOut = nullptr;
};

/**
 *  ffmpeg filter
 */
class CFFmpegPostproc : public CPostproc
{
public:
  CFFmpegPostproc();
  ~CFFmpegPostproc() override;
  bool PreInit(CVaapiConfig &config, SDiMethods *methods = NULL) override;
  bool Init(EINTERLACEMETHOD method) override;
  bool AddPicture(CVaapiDecodedPicture &inPic) override;
  bool Filter(CVaapiProcessedPicture &outPic) override;
  void ClearRef(CVaapiProcessedPicture &pic) override;
  void Flush() override;
  bool UpdateDeintMethod(EINTERLACEMETHOD method) override;
  bool Drain() override;
  bool DoesSync() override;
  bool UseVideoSurface() override;
  void Discard(COutput *output, ReadyToDispose cb) override;
protected:
  bool CheckSuccess(VAStatus status, const std::string& function);
  void Close();
  DllLibSSE4 m_dllSSE4;
  uint8_t *m_cache;
  AVFilterGraph* m_pFilterGraph;
  AVFilterContext* m_pFilterIn;
  AVFilterContext* m_pFilterOut;
  AVFrame *m_pFilterFrameIn;
  AVFrame *m_pFilterFrameOut;
  bool m_graphFed = false; //!< graph received pictures and may still hold some
  bool m_graphEof = false; //!< graph was drained, it has to be rebuilt before reuse
  EINTERLACEMETHOD m_diMethod;
  VideoPicture m_DVDPic;
  double m_frametime;
  double m_lastOutPts;
  ReadyToDispose m_cbDispose = nullptr;
  COutput *m_pOut;
  int m_refsToPics = 0;
};

}
