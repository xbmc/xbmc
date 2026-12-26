/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebBackendWayland.h"

#include "ServiceBroker.h"
#include "WebAudioServer.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/InputManager.h"
#include "input/keyboard/Key.h"
#include "input/mouse/MouseTypes.h"
#include "input/touch/generic/GenericTouchInputHandler.h"
#include "kodi-web-audio.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include "web/WebCdm.h"
#include "web/WebChannelBody.h"
#include "web/WebKeyRouter.h"
#include "web/WebPageGeometry.h"
#include "web/WebRemoteKeys.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#include "windowing/XBMC_events.h"

#include "platform/linux/waylandhost/WaylandBuffer.h"
#include "platform/linux/waylandhost/WaylandSurface.h"

#if defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"
#include "windowing/gbm/drm/DRMUtils.h"

#include "platform/linux/input/LibInputSettings.h"
#endif

#if defined(HAS_GLES)
#include "WebVideoServer.h"
#include "kodi-web-video.h"
#endif

#if defined(HAVE_GBM) && defined(HAS_GLES) && defined(HAVE_LINUX_DMA_HEAP)
#include "FileItem.h"
#include "FileItemList.h"
#include "filesystem/Directory.h"
#include "utils/DMAHeapBufferObject.h"
#include "utils/URIUtils.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#include <drm_fourcc.h>
#include <xf86drmMode.h>
#endif

#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

#include <linux/input-event-codes.h>
#include <sys/stat.h>
#include <xf86drm.h>

using namespace KODI::WEB;
using namespace KODI::WAYLANDHOST;

namespace
{

// WebKit's product token, frozen on every port
constexpr const char* ENGINE_PRODUCT = "AppleWebKit/605.1.15 (KHTML, like Gecko)";
constexpr const char* DATA_DIRECTORY = "special://profile/webdata";
constexpr const char* CACHE_DIRECTORY = "special://temp/webcache";
constexpr const char* ENGINE_REPORT = "special://profile/webengine.json";
constexpr const char* AUDIO_SOCKET = "special://temp/webaudio.sock";

// keys pressed with these are shortcuts of Kodi rather than keys of a remote
constexpr int COMBINATION_MODIFIERS =
    XBMCKMOD_CTRL | XBMCKMOD_ALT | XBMCKMOD_SHIFT | XBMCKMOD_META | XBMCKMOD_SUPER;

// one step of a mouse wheel, by the definition of wl_pointer.axis_value120
constexpr int32_t WHEEL_STEP_VALUE120 = 120;

std::optional<uint32_t> EvdevButton(KODI::MOUSE::BUTTON_ID button)
{
  using KODI::MOUSE::BUTTON_ID;
  switch (button)
  {
    case BUTTON_ID::LEFT:
      return BTN_LEFT;
    case BUTTON_ID::RIGHT:
      return BTN_RIGHT;
    case BUTTON_ID::MIDDLE:
      return BTN_MIDDLE;
    case BUTTON_ID::BUTTON4:
      return BTN_SIDE;
    case BUTTON_ID::BUTTON5:
      return BTN_EXTRA;
    default:
      return {};
  }
}

// Kodi shows its screensaver or turned the display off; input wakes it through Kodi
bool DisplayAsleep()
{
  const auto appPower =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  return appPower->IsDPMSActive() || appPower->IsInScreenSaver();
}

KODI::WINDOWING::PageBuffer PageBufferOf(std::shared_ptr<CWaylandBuffer> buffer)
{
  KODI::WINDOWING::PageBuffer page;
  page.kind = KODI::WINDOWING::PageBufferKind::DMA_BUF;
  page.width = buffer->GetWidth();
  page.height = buffer->GetHeight();
  page.fourcc = buffer->GetFormat();
  page.modifier = buffer->GetModifier();
  page.planeCount = buffer->GetPlaneCount();
  for (unsigned int i = 0; i < page.planeCount; ++i)
  {
    const DmaBufPlane& plane = buffer->GetPlane(i);
    page.planes[i] = {plane.fd, plane.offset, plane.stride};
  }
  page.premultipliedAlpha = true;
  page.release = [buffer = std::move(buffer)] { buffer->Unlock(); };
  return page;
}

std::string FirstRenderNode()
{
  std::string path;
  drmDevicePtr devices[16] = {};
  const int count = drmGetDevices2(0, devices, std::size(devices));
  for (int i = 0; i < count && path.empty(); ++i)
  {
    if (devices[i]->available_nodes & (1 << DRM_NODE_RENDER))
      path = devices[i]->nodes[DRM_NODE_RENDER];
  }
  if (count > 0)
    drmFreeDevices(devices, count);
  return path;
}

// pages lay out at the screen's resolution, whatever size Kodi's GUI renders at
WaylandHostConfig OutputMode()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO resolution = gfx.GetResInfo();
  WaylandHostConfig mode;
  mode.width = resolution.iScreenWidth;
  mode.height = resolution.iScreenHeight;
  mode.refreshMilliHz = static_cast<int32_t>(std::lround(gfx.GetFPS() * 1000.0f));
  return mode;
}

WaylandHostConfig HostConfig()
{
  WaylandHostConfig config = OutputMode();

#if defined(HAVE_GBM)
  if (auto* gbm =
          dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
  {
    if (auto drm = gbm->GetDrm())
    {
      config.renderDevicePath = drm->GetRenderDevicePath();
      struct stat st{};
      if (fstat(drm->GetFileDescriptor(), &st) == 0)
        config.scanoutDevice = st.st_rdev;
    }
    config.keyboardLayout = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
        CLibInputSettings::SETTING_INPUT_LIBINPUTKEYBOARDLAYOUT);
    std::tie(config.physicalWidth, config.physicalHeight) = gbm->GetPhysicalSize();
  }
#endif
  if (config.renderDevicePath.empty())
    config.renderDevicePath = FirstRenderNode();
  return config;
}

#if defined(HAVE_GBM) && defined(HAS_GLES)
constexpr const char* VIDEO_SOCKET = "special://temp/webvideo.sock";

// pages' video goes to a display plane where Kodi's own video goes to one
bool VideoOnPlane()
{
  constexpr int PRIME_RENDER_DIRECT = 0;
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
             CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER) == PRIME_RENDER_DIRECT;
}

std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> AtomicDrm()
{
  using namespace KODI::WINDOWING::GBM;
  auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  return gbm ? std::dynamic_pointer_cast<CDRMAtomic>(gbm->GetDrm()) : nullptr;
}

std::vector<std::pair<uint32_t, uint64_t>> PlaneVideoFormats(
    const std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic>& drm)
{
  if (!drm || !VideoOnPlane())
    return {};
  return drm->GetVideoFormats();
}
#endif

#if defined(HAVE_GBM) && defined(HAS_GLES) && defined(HAVE_LINUX_DMA_HEAP)
constexpr const char* DMA_HEAP_DIR = "/dev/dma_heap/";
constexpr const char* SYSTEM_DMA_HEAP = "system";

// the system heap first, which leaves contiguous memory to the devices that need it
std::vector<std::string> DmaHeaps()
{
  CFileItemList items;
  std::vector<std::string> heaps;
  if (!XFILE::CDirectory::GetDirectory(DMA_HEAP_DIR, items, "", XFILE::DIR_FLAG_NO_FILE_DIRS))
    return heaps;

  for (const auto& item : items)
    heaps.push_back(URIUtils::GetFileName(item->GetPath()));
  std::ranges::sort(heaps, {}, [](const std::string& heap)
                    { return std::make_pair(heap != SYSTEM_DMA_HEAP, heap); });
  return heaps;
}

// a screen-sized NV12 frame, as a page's video brings: a smaller one may be contiguous from any heap
bool HeapScansOut(int drmFd, const std::string& heap, uint32_t width, uint32_t height)
{
  CDMAHeapBufferObject buffer(DMA_HEAP_DIR + heap);
  const uint32_t lumaSize = width * height;
  if (!buffer.CreateBufferObject(static_cast<uint64_t>(lumaSize) + lumaSize / 2))
    return false;

  uint32_t handle = 0;
  if (drmPrimeFDToHandle(drmFd, buffer.GetFd(), &handle) < 0)
  {
    CLog::Log(LOGDEBUG, "CWebBackendWayland: cannot import from dma-heap {}: {}", heap,
              strerror(errno));
    return false;
  }

  const uint32_t handles[4] = {handle, handle};
  const uint32_t pitches[4] = {width, width};
  const uint32_t offsets[4] = {0, lumaSize};
  uint32_t fbId = 0;
  const bool added = drmModeAddFB2(drmFd, width, height, DRM_FORMAT_NV12, handles, pitches, offsets,
                                   &fbId, 0) == 0;
  if (added)
    drmModeRmFB(drmFd, fbId);
  else
    CLog::Log(LOGDEBUG, "CWebBackendWayland: no framebuffer from dma-heap {}: {}", heap,
              strerror(errno));

  drm_gem_close close{};
  close.handle = handle;
  drmIoctl(drmFd, DRM_IOCTL_GEM_CLOSE, &close);
  return added;
}

std::string ScanoutDmaHeap(int drmFd, uint32_t width, uint32_t height)
{
  for (const std::string& heap : DmaHeaps())
  {
    if (HeapScansOut(drmFd, heap, width, height))
      return heap;
  }
  return {};
}
#endif

std::optional<BridgeBody> BodyOf(std::string_view data)
{
  if (data.size() > std::numeric_limits<uint32_t>::max())
    return {};

  KODI::UTILS::POSIX::CFileHandle fd = WriteWebChannelBody(data);
  if (!fd)
    return {};

  return BridgeBody{std::move(fd), static_cast<uint32_t>(data.size())};
}

std::optional<BridgeMessage> BridgeMessageOf(const WebChannelMessage& message)
{
  std::optional<BridgeBody> envelope = BodyOf(message.envelope);
  if (!envelope)
    return {};

  BridgeMessage result{std::move(*envelope), {}};
  for (const std::string_view body : message.bodies)
  {
    std::optional<BridgeBody> written = BodyOf(body);
    if (!written)
      return {};
    result.bodies.push_back(std::move(*written));
  }
  return result;
}

} // unnamed namespace

#if defined(HAS_GLES)
class CWebBackendWayland::CVideoLayer : public IWebVideoObserver
{
public:
  explicit CVideoLayer(CWebBackendWayland& backend) : m_backend(backend)
  {
    m_server.SetObserver(this);
  }
  ~CVideoLayer() override { m_server.Stop(); }

  CWebVideoServer& Server() { return m_server; }

  // implementation of IWebVideoObserver
  void OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) override
  {
    m_backend.OnVideoFrame(frame, format);
  }
  void OnWebVideoClear() override { m_backend.OnVideoClear(); }
  void OnWebVideoRect(const CRect& rect) override { m_backend.OnVideoRect(rect); }

private:
  CWebBackendWayland& m_backend;
  CWebVideoServer m_server;
};
#else
class CWebBackendWayland::CVideoLayer
{
};
#endif

std::unique_ptr<IWebBackend> KODI::WEB::CreateWebBackend()
{
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_WEB_ENABLED))
    return nullptr;

  return std::make_unique<CWebBackendWayland>();
}

CWebBackendWayland::CWebBackendWayland() : CThread("WebBackendWayland")
{
}

CWebBackendWayland::~CWebBackendWayland()
{
  Stop();
}

bool CWebBackendWayland::Start(IWebBackendObserver& observer)
{
  WaylandHostConfig config = HostConfig();
  if (config.renderDevicePath.empty())
  {
    CLog::LogF(LOGERROR, "no render device for the web engine");
    return false;
  }

  CLog::LogF(LOGINFO, "hosting {}x{} ({}x{} mm) at {} mHz on {}", config.width, config.height,
             config.physicalWidth, config.physicalHeight, config.refreshMilliHz,
             config.renderDevicePath);

  const std::optional<WebEngineAbilities> reported = LoadEngineAbilities(
      ENGINE_REPORT, CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
                         CSettings::SETTING_WEB_CLIENTCOMMAND));
  if (reported)
    CLog::LogF(LOGINFO, "the web engine reported last as {}", reported->engine);

  m_observer = &observer;
  m_width = static_cast<float>(config.width);
  m_height = static_cast<float>(config.height);
  m_host =
      std::make_shared<CWaylandHost>(static_cast<IWaylandHostObserver&>(*this), std::move(config));
  if (!m_host->Start())
  {
    m_host.reset();
    return false;
  }

  auto audio = std::make_unique<CWebAudioServer>();
  if (!audio->Start(CSpecialProtocol::TranslatePath(AUDIO_SOCKET)))
    audio.reset();

  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);
  CServiceBroker::GetWinSystem()->Register(this);
  CServiceBroker::GetSettingsComponent()->GetSettings()->RegisterCallback(
      this, {CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER});
  CServiceBroker::GetInputManager().RegisterKeyboardEventHandler(this);
  CServiceBroker::GetInputManager().RegisterMouseDriverHandler(this);
  CGenericTouchInputHandler::GetInstance().RegisterEventHandler(this);

  std::unique_lock lock(m_critSection);
  m_started = true;
  m_abilities = reported.value_or(WebEngineAbilities{});
  m_audio = std::move(audio);
  Create();
  return true;
}

void CWebBackendWayland::Stop()
{
  if (!EndStarted())
    return;

  CGenericTouchInputHandler::GetInstance().UnregisterEventHandler(this);
  CServiceBroker::GetInputManager().UnregisterMouseDriverHandler(this);
  CServiceBroker::GetInputManager().UnregisterKeyboardEventHandler(this);
  CServiceBroker::GetSettingsComponent()->GetSettings()->UnregisterCallback(this);
  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
  CServiceBroker::GetWinSystem()->Unregister(this);
  m_host->Stop();
  std::unique_ptr<CVideoLayer> videoLayer;
  std::unique_ptr<CWebAudioServer> audio;
  {
    std::unique_lock lock(m_critSection);
    videoLayer = std::move(m_videoLayer);
    audio = std::move(m_audio);
  }
  videoLayer.reset();
  audio.reset();
  StopTasks();
  StopThread(true);
  m_host.reset();
  m_observer = nullptr;
}

bool CWebBackendWayland::EndStarted()
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return false;

  m_started = false;
  SetEngineState(EngineState::STOPPED);
  m_staleRun.reset();
  m_pending.clear();
  m_clears.clear();
  m_views.clear();
  m_nextViews.clear();
  m_startAfterEnd = false;
  m_pointerAreas.clear();
  m_videoLayerView = INVALID_WEB_VIEW;
  layer = SetShownView(INVALID_WEB_VIEW);
  m_engineChanged.notifyAll();
  return true;
}

bool CWebBackendWayland::HasCapability(WebCapability capability) const
{
  std::unique_lock lock(m_critSection);
  switch (capability)
  {
    case WebCapability::PLATFORM_KEY_SYSTEMS:
      return false;
    case WebCapability::STORAGE_PROFILES:
    case WebCapability::INPUT_FROM_KODI:
    case WebCapability::SOFTWARE_DECODING_CHOICE:
    case WebCapability::TEXT_ENTRY_IN_ANY_FRAME:
      return true;
    case WebCapability::CDM_FROM_KODI:
      return m_abilities.cdmFromKodi;
    case WebCapability::UPLINK:
      return m_abilities.uplink;
    case WebCapability::VIDEO_LAYER:
      return VideoLayerChosen();
    case WebCapability::AUDIO_THROUGH_KODI:
      return m_audio && m_abilities.audioToKodi;
  }
  return false;
}

// whether the window system shows page video on its video layer, as the user chose, is the view
// manager's to know
bool CWebBackendWayland::VideoLayerChosen() const
{
  return m_videoLayer && m_abilities.videoToKodi;
}

KODI::WINDOWING::PageSource CWebBackendWayland::GetPageSource() const
{
  return {{}, {WINDOWING::PageBufferKind::DMA_BUF}};
}

std::string CWebBackendWayland::GetEngineProduct() const
{
  return ENGINE_PRODUCT;
}

void CWebBackendWayland::PrepareEngine(CEvent* cancel)
{
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_WEB_PRELOAD))
    return;

  std::unique_lock lock(m_critSection);
  StartEngine();
  if (cancel)
    AwaitSettledEngine(lock, *cancel);
}

void CWebBackendWayland::AwaitEngine(CEvent& cancel)
{
  std::unique_lock lock(m_critSection);
  StartEngine();
  AwaitSettledEngine(lock, cancel);
}

// with m_critSection held
bool CWebBackendWayland::EngineInTransition() const
{
  return m_engine == EngineState::STARTING || m_engine == EngineState::ENDING;
}

// with m_critSection held
void CWebBackendWayland::SetEngineState(EngineState state)
{
  m_engine = state;
  if (EngineInTransition())
    m_engineSettled.Reset();
  else
    m_engineSettled.Set();
}

// with m_critSection held by lock, which the wait releases
void CWebBackendWayland::AwaitSettledEngine(std::unique_lock<CCriticalSection>& lock,
                                            CEvent& cancel)
{
  while (EngineInTransition())
  {
    lock.unlock();
    XbmcThreads::CEventGroup events{&m_engineSettled, &cancel};
    const CEvent* woken = events.wait();
    lock.lock();
    if (woken == &cancel)
      return;
  }
}

void CWebBackendWayland::StartEngine()
{
  if (!m_started || m_hostEnded)
    return;
  if (m_engine == EngineState::ENDING)
    m_startAfterEnd = true;
  if (m_engine != EngineState::STOPPED)
    return;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  // the engine keeps the storage of its profiles under XDG_DATA_HOME, which in Kodi's profile
  // survives restarts and follows the Kodi profile in use
  std::map<std::string, std::string> env{
      {"WPE_PLATFORM", "wayland"},
      {"XDG_DATA_HOME", CSpecialProtocol::TranslatePath(DATA_DIRECTORY)},
      {"XDG_CACHE_HOME", CSpecialProtocol::TranslatePath(CACHE_DIRECTORY)}};
  // the client reads the CDM once, when it starts
  if (!m_cdmDirectory.empty())
    env.emplace("KODI_WEB_CDM_DIR", m_cdmDirectory);
  m_engineCdm = WidevineCdmIn(m_cdmDirectory);
  // kodi-webview routes pages' audio to its sinks only where the socket is named
  if (m_audio)
    env.emplace(KODI_WEB_AUDIO_ENV, m_audio->GetPath());
  UpdateVideoLayer();
#if defined(HAS_GLES)
  // kodi-webview routes pages' video to its sinks only where the socket is named
  if (m_videoLayer)
    env.emplace(KODI_WEB_VIDEO_ENV, m_videoLayer->Server().GetPath());
#endif

  SetEngineState(EngineState::STARTING);
  ++m_engineRun;
  m_abilitiesReported = false;
  m_engineClient = settings->GetString(CSettings::SETTING_WEB_CLIENTCOMMAND);
  m_host->SpawnClient({m_engineClient}, std::move(env));
}

void CWebBackendWayland::SetCdmDirectory(const std::string& directory)
{
  std::unique_lock lock(m_critSection);
  m_cdmDirectory = directory;
  if (WidevineCdmIn(directory) != m_engineCdm)
    EndEngineAndWait(lock, "another Widevine CDM");
}

void CWebBackendWayland::StopEngine()
{
  std::unique_lock lock(m_critSection);
  EndEngineAndWait(lock, "other settings");
}

// with m_critSection held; a later run means the one ended is over, as an engine starts only once
// the last one stopped, and another thread may start one before this one wakes
void CWebBackendWayland::EndEngineAndWait(std::unique_lock<CCriticalSection>& lock,
                                          const std::string& reason)
{
  if (!m_started || m_engine == EngineState::STOPPED)
    return;

  if (m_engine != EngineState::ENDING)
    CLog::LogF(LOGINFO, "ending the web engine, which started with {}", reason);
  const unsigned int run = m_engineRun;
  BeginEngineEnd();
  m_engineChanged.wait(lock, [this, run]
                       { return m_engine == EngineState::STOPPED || m_engineRun != run; });
}

// with m_critSection held; the observer takes an engine's report of what it can do for that of an
// engine started after the staleness, so a starting engine is reported stale after its own report
void CWebBackendWayland::ReportEngineStale()
{
  if (m_engine == EngineState::STARTING)
  {
    m_staleRun = m_engineRun;
    return;
  }
  PostTask([this] { m_observer->OnEngineStale(); });
}

// The engine learns about Kodi's video layer only when it starts, see StartEngine().
void CWebBackendWayland::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  std::unique_lock lock(m_critSection);
  const bool wanted = AtomicDrm() && VideoOnPlane();
  if (!m_started || m_engine == EngineState::STOPPED || m_engine == EngineState::ENDING ||
      wanted == (m_videoLayer != nullptr))
    return;

  ReportEngineStale();
#endif
}

// with m_critSection held; an engine started already keeps the socket it was given
void CWebBackendWayland::UpdateVideoLayer()
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  const auto drm = AtomicDrm();
  std::vector<std::pair<uint32_t, uint64_t>> formats = PlaneVideoFormats(drm);
  m_videoPlaneOffered = !formats.empty();
  if (formats.empty())
  {
    m_videoLayer.reset();
    return;
  }
  if (m_videoLayer)
    return;

  std::function<std::string()> dmaHeap;
#if defined(HAVE_LINUX_DMA_HEAP)
  const RESOLUTION_INFO mode = drm->GetCurrentMode();
  dmaHeap = [drm, width = static_cast<uint32_t>(mode.iScreenWidth),
             height = static_cast<uint32_t>(mode.iScreenHeight)]
  { return ScanoutDmaHeap(drm->GetFileDescriptor(), width, height); };
#endif

  m_videoLayer = std::make_unique<CVideoLayer>(*this);
  if (!m_videoLayer->Server().Start(CSpecialProtocol::TranslatePath(VIDEO_SOCKET),
                                    std::move(formats), std::move(dmaHeap)))
  {
    m_videoLayer.reset();
    return;
  }
  if (m_videoLayerView != INVALID_WEB_VIEW)
    m_videoLayer->Server().Accept();
#endif
}

void CWebBackendWayland::SetViewVideoLayer(WebViewId view, bool granted)
{
#if defined(HAS_GLES)
  {
    std::unique_lock lock(m_critSection);
    if (!m_videoLayer)
      return;

    if (granted)
    {
      if (m_videoLayerView == view || !m_views.contains(view))
        return;
      m_videoLayerView = view;
      m_videoLayer->Server().Accept();
    }
    else
    {
      if (m_videoLayerView != view)
        return;
      m_videoLayerView = INVALID_WEB_VIEW;
      m_videoLayer->Server().Decline();
    }
  }
  m_observer->OnViewVideoLayer(view, granted);
#endif
}

WebViewId CWebBackendWayland::VideoLayerView() const
{
  return m_videoLayerView;
}

void CWebBackendWayland::OnVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format)
{
  const WebViewId view = VideoLayerView();
  if (view == INVALID_WEB_VIEW)
  {
    frame->Release();
    return;
  }
  m_observer->OnViewVideoFrame(view, frame, format);
}

void CWebBackendWayland::OnVideoRect(const CRect& rect)
{
  const WebViewId view = VideoLayerView();
  if (view != INVALID_WEB_VIEW)
    m_observer->OnViewVideoRect(view, rect);
}

void CWebBackendWayland::OnVideoClear()
{
  const WebViewId view = VideoLayerView();
  if (view != INVALID_WEB_VIEW)
    m_observer->OnViewVideoClear(view);
}

void CWebBackendWayland::OpenView(WebViewId view, const WebViewSetup& setup)
{
  std::unique_lock lock(m_critSection);
  if (m_hostEnded)
  {
    PostTask([this, view] { m_observer->OnViewUnavailable(view, "the web host has stopped"); });
    return;
  }
  m_views[view] = false;
  if (m_engine == EngineState::ENDING)
  {
    m_nextViews[view] = setup;
    m_startAfterEnd = true;
    return;
  }
  if (setup.viewportWidth > 0 && setup.viewportHeight > 0)
    m_viewports[view] =
        CSize(static_cast<float>(setup.viewportWidth), static_cast<float>(setup.viewportHeight));
  StartEngine();
  m_channel.OpenView(view, setup);
}

void CWebBackendWayland::CloseView(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  if (m_nextViews.erase(view) > 0)
  {
    m_views.erase(view);
    PostTask([this, view] { OnViewClosed(view); });
    return;
  }
  m_channel.CloseView(view);
}

void CWebBackendWayland::SetViewVisible(WebViewId view,
                                        std::shared_ptr<WINDOWING::IPageLayer> layer)
{
  const bool visible = layer != nullptr;
  const bool scanout = visible && layer->GetAllocation().scanout;
  std::shared_ptr<WINDOWING::IPageLayer> hidden;
  std::weak_ptr<CWaylandHost> host;
  {
    std::unique_lock lock(m_critSection);
    if (!m_views.contains(view))
      return;

    if (visible)
      hidden = SetShownView(view, layer);
    else if (m_shownView == view)
      hidden = SetShownView(INVALID_WEB_VIEW);
    if (m_started)
    {
      m_host->BridgeFocusView(m_shownView);
      if (visible)
      {
        m_host->SetScanout(scanout);
        m_host->Post([this, view] { ShowCurrentBuffer(view); });
      }
      host = m_host;
    }
    m_channel.SetViewVisible(view, visible);
  }

  if (visible)
    layer->SetFrameCallback(
        [host]
        {
          if (const auto running = host.lock())
            running->FrameDone();
        });
}

void CWebBackendWayland::SetViewPointerArea(WebViewId view, const std::optional<CRect>& area)
{
  {
    std::unique_lock lock(m_critSection);
    if (area)
    {
      if (!m_views.contains(view))
        return;
      CLog::LogF(LOGDEBUG, "view {} takes the pointer in {}x{}+{}+{}", view, area->Width(),
                 area->Height(), area->x1, area->y1);
      m_pointerAreas[view] = *area;
      return;
    }
    if (m_pointerAreas.erase(view) == 0)
      return;
    CLog::LogF(LOGDEBUG, "view {} leaves the pointer to Kodi", view);
  }

  // Kodi takes the pointer back: the page sees its buttons released and its touch cancelled.
  if (m_pointerView == view)
    LeavePage();

  std::unique_lock touchLock(m_touchSection);
  if (m_touchView != view || m_touchPoints.empty() || m_touchCancelled)
    return;
  m_touchCancelled = true;
  std::unique_lock lock(m_critSection);
  if (m_started)
    m_host->TouchCancel();
}

// The engine lays a page out at its surface's size, so the page shows evenly scaled and keeps its
// viewport.
void CWebBackendWayland::SetViewPageRect(WebViewId view, const CRect& screenPixels)
{
  std::unique_lock lock(m_critSection);
  if (!m_views.contains(view))
    return;

  const auto viewport = m_viewports.find(view);
  const CSize size =
      PageSurfaceSize(screenPixels, viewport != m_viewports.end() ? viewport->second : CSize(),
                      CSize(m_width, m_height));
  if (size.IsZero() || size == ViewSize(view))
    return;

  CLog::LogF(LOGDEBUG, "view {} lays its page out at {:.0f}x{:.0f}", view, size.Width(),
             size.Height());
  m_viewSizes[view] = size;
  if (m_started)
    m_host->Post([this] { SizeSurfaces(); });
}

bool CWebBackendWayland::GetViewSize(WebViewId view, float& width, float& height) const
{
  std::unique_lock lock(m_critSection);
  if (!m_views.contains(view))
    return false;

  const CSize size = ViewSize(view);
  width = size.Width();
  height = size.Height();
  return true;
}

// With m_critSection held; empty for the output's size. Until Kodi places the page, a page with a
// viewport is laid out for the whole screen, so that it does not load at a size it then loses.
CSize CWebBackendWayland::SurfaceSize(WebViewId view) const
{
  const auto placed = m_viewSizes.find(view);
  if (placed != m_viewSizes.end())
    return placed->second;

  const auto viewport = m_viewports.find(view);
  if (viewport == m_viewports.end())
    return {};
  return PageSurfaceSize(CRect(0.0f, 0.0f, m_width, m_height), viewport->second,
                         CSize(m_width, m_height));
}

// with m_critSection held
CSize CWebBackendWayland::ViewSize(WebViewId view) const
{
  const CSize size = SurfaceSize(view);
  return size.IsZero() ? CSize(m_width, m_height) : size;
}

// on the host thread, the only one the surfaces may be used on
void CWebBackendWayland::SizeSurfaces()
{
  std::unique_lock lock(m_critSection);
  for (const auto& [surface, view] : m_surfaceViews)
  {
    const CSize size = SurfaceSize(view);
    surface->SetSize(static_cast<int32_t>(size.Width()), static_cast<int32_t>(size.Height()));
  }
}

void CWebBackendWayland::OnResetDisplay()
{
  const WaylandHostConfig mode = OutputMode();
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return;

  m_width = static_cast<float>(mode.width);
  m_height = static_cast<float>(mode.height);
  m_host->SetOutputMode(mode.width, mode.height, mode.refreshMilliHz);
  m_host->Post([this] { SizeSurfaces(); });

#if defined(HAVE_GBM) && defined(HAS_GLES)
  // the plane roles, chosen again before a display reset, decide whether a video plane is offered
  const bool offered = !PlaneVideoFormats(AtomicDrm()).empty();
  if (m_engine == EngineState::STOPPED || offered == m_videoPlaneOffered)
    return;

  PostTask([this] { m_observer->OnEngineStale(); });
#endif
}

void CWebBackendWayland::LoadUrl(WebViewId view, const std::string& url)
{
  m_channel.LoadUrl(view, url);
}

void CWebBackendWayland::Navigate(WebViewId view, WebNavigation navigation)
{
  m_channel.Navigate(view, navigation);
}

void CWebBackendWayland::RunScript(WebViewId view, const std::string& script)
{
  m_channel.RunScript(view, script);
}

void CWebBackendWayland::SendKey(WebViewId view, WebRemoteKey key, bool down)
{
  if (KeyView() != view)
    return;

  std::unique_lock lock(m_critSection);
  if (m_started)
    m_host->KeyboardKey(WebRemoteKeyInputCode(key), down);
}

void CWebBackendWayland::EnterText(WebViewId view, const std::string& text)
{
  if (KeyView() != view)
    return;

  std::unique_lock lock(m_critSection);
  if (m_started)
    m_host->TextInputCommit(text);
}

void CWebBackendWayland::KeepTextFieldAbove(WebViewId view, float coveredTop)
{
  std::unique_lock lock(m_textSection);
  m_coveredView = coveredTop < 1.0f ? view : INVALID_WEB_VIEW;
  m_coveredTop = coveredTop;
  m_scrolledCaretY.reset();
  lock.unlock();
  KeepCaretAbove();
}

void CWebBackendWayland::OnTextInputEnabled(const WAYLANDHOST::TextInputState& state)
{
  OnTextInputUpdated(state);
}

void CWebBackendWayland::OnTextInputUpdated(const WAYLANDHOST::TextInputState& state)
{
  std::unique_lock lock(m_textSection);
  m_textInput = state;
  lock.unlock();
  KeepCaretAbove();
}

void CWebBackendWayland::OnTextInputDisabled()
{
  std::unique_lock lock(m_textSection);
  m_textInput.reset();
}

// One caret height of the page stays visible above the keys; a page that cannot scroll reports
// the same caret again, so each position is scrolled for once.
void CWebBackendWayland::KeepCaretAbove()
{
  const WebViewId view = KeyView();
  if (view == INVALID_WEB_VIEW)
    return;

  float height;
  {
    std::unique_lock lock(m_critSection);
    if (!m_started)
      return;
    height = ViewSize(view).Height();
  }

  std::unique_lock lock(m_textSection);
  if (m_coveredView != view || !m_textInput || m_textInput->caretHeight <= 0)
    return;

  const int32_t limit =
      static_cast<int32_t>(std::lround(m_coveredTop * height)) - m_textInput->caretHeight;
  const int32_t caretBottom = m_textInput->caretY + m_textInput->caretHeight;
  if (caretBottom <= limit || m_scrolledCaretY == m_textInput->caretY)
    return;

  m_scrolledCaretY = m_textInput->caretY;
  const int32_t x = m_textInput->caretX;
  const int32_t y = m_textInput->caretY;
  lock.unlock();

  std::unique_lock hostLock(m_critSection);
  if (m_started)
    m_host->PointerScroll(x, y, caretBottom - limit);
}

void CWebBackendWayland::AnswerPageRequest(WebViewId view,
                                           WebRequestId request,
                                           const std::string& answer)
{
  m_channel.AnswerPageRequest(view, request, answer);
}

void CWebBackendWayland::AnswerDocumentRequest(WebViewId view,
                                               WebRequestId request,
                                               const std::optional<WebDocument>& document)
{
  m_channel.AnswerDocumentRequest(view, request, document);
}

void CWebBackendWayland::AnswerResourceRequest(WebViewId view,
                                               WebRequestId request,
                                               const std::optional<WebResource>& resource)
{
  m_channel.AnswerResourceRequest(view, request, resource);
}

void CWebBackendWayland::ClearStorage(const std::string& profile)
{
  std::unique_lock lock(m_critSection);
  // The client keeps the profile's data, so it is started for the clear.
  StartEngine();
  if (m_clears.insert(profile).second && m_engine == EngineState::READY)
    m_channel.ClearStorage(profile);
}

// a READY engine has every kept clear already, a starting one gets them when it is ready
void CWebBackendWayland::ResumeStorageClears()
{
  std::unique_lock lock(m_critSection);
  if (!m_clears.empty())
    StartEngine();
}

void CWebBackendWayland::SetContentFilterList(const std::string& name, const std::string& file)
{
  std::unique_lock lock(m_critSection);
  if (file.empty())
    m_filterLists.erase(name);
  else
    m_filterLists[name] = file;
  if (m_engine != EngineState::READY)
    return;
  lock.unlock();

  SendContentFilterList(name, file);
}

void CWebBackendWayland::SendContentFilterList(const std::string& name, const std::string& file)
{
  if (file.empty())
  {
    m_channel.SetContentFilterList(name, std::nullopt);
    return;
  }

  std::vector<uint8_t> rules;
  if (XFILE::CFile().LoadFile(file, rules) <= 0)
  {
    CLog::LogF(LOGERROR, "the rules of content filter list {} cannot be read from {}", name, file);
    m_observer->OnContentFilterListPrepared(name, false);
    return;
  }
  m_channel.SetContentFilterList(
      name, std::string_view(reinterpret_cast<const char*>(rules.data()), rules.size()));
}

void CWebBackendWayland::OnEngineAbilities(const WebEngineAbilities& abilities)
{
  std::string client;
  {
    std::unique_lock lock(m_critSection);
    m_abilities = abilities;
    m_abilitiesReported = true;
    client = m_engineClient;
  }
  SaveEngineAbilities(ENGINE_REPORT, client, abilities);
  m_observer->OnEngineAbilities(abilities);
}

void CWebBackendWayland::OnViewCreated(WebViewId view)
{
  if (!MarkViewCreated(view))
    return;

  m_observer->OnViewCreated(view);
}

bool CWebBackendWayland::MarkViewCreated(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return false;

  it->second = true;
  return true;
}

void CWebBackendWayland::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  ForgetView(view);
  m_observer->OnViewUnavailable(view, reason);
}

void CWebBackendWayland::OnViewClosed(WebViewId view)
{
  ForgetView(view);
  m_observer->OnViewClosed(view);
}

void CWebBackendWayland::OnViewExit(WebViewId view)
{
  m_observer->OnViewExit(view);
}

void CWebBackendWayland::ForgetView(WebViewId view)
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  std::unique_lock lock(m_critSection);
  m_views.erase(view);
  m_viewports.erase(view);
  m_viewSizes.erase(view);
  m_pointerAreas.erase(view);
  if (m_shownView != view)
    return;

  layer = SetShownView(INVALID_WEB_VIEW);
  if (m_started)
    m_host->BridgeFocusView(INVALID_WEB_VIEW);
}

// with m_critSection held; the caller lets go of the layer returned once it released the section
std::shared_ptr<KODI::WINDOWING::IPageLayer> CWebBackendWayland::SetShownView(
    WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer)
{
  m_shownView = view;
  return std::exchange(m_pageLayer, std::move(layer));
}

void CWebBackendWayland::OnViewNewDocument(WebViewId view, const std::string& url)
{
  m_observer->OnViewNewDocument(view, url);
}

void CWebBackendWayland::OnViewUrl(WebViewId view, const std::string& url)
{
  m_observer->OnViewUrl(view, url);
}

void CWebBackendWayland::OnViewTitle(WebViewId view, const std::string& title)
{
  m_observer->OnViewTitle(view, title);
}

void CWebBackendWayland::OnViewHistory(WebViewId view, bool canGoBack, bool canGoForward)
{
  m_observer->OnViewHistory(view, canGoBack, canGoForward);
}

void CWebBackendWayland::OnViewPageRequest(WebViewId view,
                                           WebRequestId request,
                                           const std::string& body)
{
  m_observer->OnViewPageRequest(view, request, body);
}

void CWebBackendWayland::OnViewDocumentRequest(WebViewId view,
                                               WebRequestId request,
                                               const WebDocumentRequest& document)
{
  m_observer->OnViewDocumentRequest(view, request, document);
}

void CWebBackendWayland::OnViewResourceRequest(WebViewId view,
                                               WebRequestId request,
                                               const std::string& url)
{
  m_observer->OnViewResourceRequest(view, request, url);
}

WebKeyTarget CWebBackendWayland::OnViewKey(WebViewId view,
                                           const WebKey& key,
                                           bool down,
                                           bool repeat)
{
  return m_observer->OnViewKey(view, key, down, repeat);
}

void CWebBackendWayland::OnViewKeyHeld(WebViewId view)
{
  m_observer->OnViewKeyHeld(view);
}

void CWebBackendWayland::OnViewInput(WebViewId view)
{
  m_observer->OnViewInput(view);
}

void CWebBackendWayland::OnViewMediaState(WebViewId view, const WebMediaState& state)
{
  m_observer->OnViewMediaState(view, state);
}

void CWebBackendWayland::OnStorageCleared(const std::string& profile)
{
  {
    std::unique_lock lock(m_critSection);
    m_clears.erase(profile);
  }
  m_observer->OnStorageCleared(profile);
}

void CWebBackendWayland::OnContentFilterListPrepared(const std::string& name, bool prepared)
{
  m_observer->OnContentFilterListPrepared(name, prepared);
}

void CWebBackendWayland::OnContentFilterListCompiling(const std::string& name,
                                                      uint64_t done,
                                                      uint64_t total)
{
  m_observer->OnContentFilterListCompiling(name, done, total);
}

void CWebBackendWayland::OnViewVideoFrame(WebViewId view,
                                          CVideoBuffer* frame,
                                          const WebVideoFormat& format)
{
  frame->Release();
}

bool CWebBackendWayland::OnKeyboardEvent(const XBMC_keysym& keysym, const CKey& key, bool pressed)
{
  if (m_passingToKodi)
    return false;

  const WebViewId view = KeyView();
  if (view != m_keyView)
  {
    m_keyView = view;
    m_viewKeys.clear();
    m_keptKey.reset();
  }
  if (view == INVALID_WEB_VIEW)
    return false;
  // Kodi wakes a sleeping display with the press, which then does nothing else.
  if (pressed && !m_viewKeys.contains(keysym.scancode) && DisplayAsleep())
    return false;
  if (!pressed && m_viewKeys.erase(keysym.scancode) == 0)
    return false;
  const bool repeat = pressed && !m_viewKeys.insert(keysym.scancode).second;

  std::optional<XBMC_keysym> kept;
  if (!pressed && m_keptKey && m_keptKey->scancode == keysym.scancode)
    kept = std::exchange(m_keptKey, std::nullopt);

  // the repeats of Kodi's keyboard tell a long press, by Kodi's own hold time
  if (repeat && m_keptKey && m_keptKey->scancode == keysym.scancode &&
      (key.GetModifiers() & CKey::MODIFIER_LONG))
  {
    m_keptKey.reset();
    m_observer->OnViewKeyHeld(view);
  }

  WebKey webKey;
  webKey.code = static_cast<int>(keysym.scancode);
  webKey.keysym = keysym;
  webKey.combination = (keysym.mod & COMBINATION_MODIFIERS) != 0;
  webKey.text = CWebKeyRouter::TypesText(keysym);

  const WebKeyTarget target = m_observer->OnViewKey(view, webKey, pressed, repeat);
  switch (target)
  {
    case WebKeyTarget::HOLD:
      m_keptKey = keysym;
      return true;
    case WebKeyTarget::NONE:
      return true;
    case WebKeyTarget::PAGE:
      if (kept)
        m_host->KeyboardKey(kept->scancode, true);
      m_host->KeyboardKey(keysym.scancode, pressed);
      return true;
    case WebKeyTarget::KODI:
      if (kept)
        PassKeyToKodi(*kept);
      return false;
  }
  return false;
}

WebViewId CWebBackendWayland::KeyView() const
{
  std::unique_lock lock(m_critSection);
  if (m_engine != EngineState::READY)
    return INVALID_WEB_VIEW;

  const auto view = m_views.find(m_shownView);
  return view != m_views.end() && view->second && m_mappedViews.contains(m_shownView)
             ? m_shownView
             : INVALID_WEB_VIEW;
}

void CWebBackendWayland::PassKeyToKodi(const XBMC_keysym& keysym)
{
  XBMC_Event event{};
  event.type = XBMC_KEYDOWN;
  event.key.keysym = keysym;
  m_passingToKodi = true;
  CServiceBroker::GetInputManager().OnEvent(event);
  m_passingToKodi = false;
}

CWebBackendWayland::PointerTarget CWebBackendWayland::PointerAt(float x, float y) const
{
  std::unique_lock lock(m_critSection);
  PointerTarget target;
  if (m_engine != EngineState::READY)
    return target;

  const auto view = m_views.find(m_shownView);
  const auto area = m_pointerAreas.find(m_shownView);
  if (view == m_views.end() || !view->second || !m_mappedViews.contains(m_shownView) ||
      area == m_pointerAreas.end())
    return target;

  const CSize size = ViewSize(m_shownView);
  target.view = m_shownView;
  target.point = WebViewPointAt(area->second, size.Width(), size.Height(), CPoint(x, y));
  return target;
}

bool CWebBackendWayland::OnPosition(int x, int y)
{
  const PointerTarget target = PointerAt(static_cast<float>(x), static_cast<float>(y));
  if (!target.point.inside || target.view != m_pointerView)
    LeavePage();
  if (!target.point.inside || DisplayAsleep())
    return false;

  m_pointerView = target.view;
  std::unique_lock lock(m_critSection);
  if (m_started)
    m_host->PointerMotion(static_cast<int32_t>(std::lround(target.point.point.x)),
                          static_cast<int32_t>(std::lround(target.point.point.y)));
  // Kodi draws the pointer, so the motion goes on to it.
  return false;
}

bool CWebBackendWayland::OnButtonPress(MOUSE::BUTTON_ID button)
{
  const MousePosition position = CServiceBroker::GetInputManager().GetMousePosition();
  const PointerTarget target =
      PointerAt(static_cast<float>(position.x), static_cast<float>(position.y));
  if (target.view == INVALID_WEB_VIEW || DisplayAsleep())
    return false;

  m_observer->OnViewInput(target.view);
  // A press beside the page in its area of the screen is the page's and goes nowhere.
  if (!target.point.inside)
    return true;
  if (m_pointerView != target.view)
    OnPosition(position.x, position.y);

  std::unique_lock lock(m_critSection);
  if (!m_started)
    return true;

  switch (button)
  {
    case MOUSE::BUTTON_ID::WHEEL_UP:
      m_host->PointerAxis(-WHEEL_STEP_VALUE120);
      return true;
    case MOUSE::BUTTON_ID::WHEEL_DOWN:
      m_host->PointerAxis(WHEEL_STEP_VALUE120);
      return true;
    default:
      break;
  }

  const std::optional<uint32_t> code = EvdevButton(button);
  if (!code)
    return false;
  m_pressedButtons.insert(*code);
  m_host->PointerButton(*code, true);
  return true;
}

void CWebBackendWayland::OnButtonRelease(MOUSE::BUTTON_ID button)
{
  const std::optional<uint32_t> code = EvdevButton(button);
  if (!code || m_pressedButtons.erase(*code) == 0)
    return;

  std::unique_lock lock(m_critSection);
  if (m_started)
    m_host->PointerButton(*code, false);
}

void CWebBackendWayland::LeavePage()
{
  if (std::exchange(m_pointerView, INVALID_WEB_VIEW) == INVALID_WEB_VIEW)
    return;

  const std::set<uint32_t> pressed = std::exchange(m_pressedButtons, {});
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return;
  for (const uint32_t code : pressed)
    m_host->PointerButton(code, false);
  m_host->PointerLeave();
}

bool CWebBackendWayland::OnTouchEvent(
    TouchInput event, float x, float y, int64_t time, int32_t pointer)
{
  const PointerTarget target = PointerAt(x, y);
  const auto surfaceX = static_cast<int32_t>(std::lround(target.point.point.x));
  const auto surfaceY = static_cast<int32_t>(std::lround(target.point.point.y));

  std::unique_lock touchLock(m_touchSection);
  switch (event)
  {
    case TouchInputDown:
      if (m_touchPoints.empty() && m_droppedTouches.empty())
      {
        // Kodi wakes a sleeping display with the touch.
        if (target.view == INVALID_WEB_VIEW || m_displayAsleep)
          return false;
        m_touchView = target.view;
        m_touchCancelled = false;
      }
      if (!target.point.inside || target.view != m_touchView)
      {
        m_droppedTouches.insert(pointer);
        return true;
      }
      m_touchPoints.insert(pointer);
      if (m_touchCancelled)
        return true;
      break;
    case TouchInputMove:
      if (m_droppedTouches.contains(pointer))
        return true;
      if (!m_touchPoints.contains(pointer))
        return false;
      if (m_touchCancelled)
        return true;
      break;
    case TouchInputUp:
      if (m_droppedTouches.erase(pointer) > 0)
        return true;
      if (m_touchPoints.erase(pointer) == 0)
        return false;
      if (m_touchCancelled)
        return true;
      break;
    case TouchInputAbort:
    {
      const bool had = !m_touchPoints.empty() || !m_droppedTouches.empty();
      m_droppedTouches.clear();
      if (m_touchPoints.empty())
        return had;
      m_touchPoints.clear();
      if (m_touchCancelled)
        return true;
      m_touchCancelled = true;
      break;
    }
    default:
      return false;
  }

  m_touchActivity = m_touchView;
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return true;

  switch (event)
  {
    case TouchInputDown:
      m_host->TouchDown(pointer, surfaceX, surfaceY);
      break;
    case TouchInputMove:
      m_host->TouchMotion(pointer, surfaceX, surfaceY);
      break;
    case TouchInputUp:
      m_host->TouchUp(pointer);
      break;
    default:
      m_host->TouchCancel();
      return true;
  }
  m_host->TouchFrame();
  return true;
}

void CWebBackendWayland::Send(const WebChannelMessage& message)
{
  std::optional<BridgeMessage> bridge = BridgeMessageOf(message);
  if (!bridge)
  {
    CLog::LogF(LOGERROR, "cannot pass a message to the web engine");
    return;
  }

  std::unique_lock lock(m_critSection);
  if (m_engine == EngineState::READY)
    m_host->BridgeSend(std::move(*bridge));
  else if (m_engine == EngineState::STARTING)
    m_pending.push_back(std::move(*bridge));
}

void CWebBackendWayland::OnSurfaceMapped(CWaylandSurface& surface)
{
  std::unique_lock lock(m_critSection);
  const auto bound = m_surfaceViews.find(&surface);
  if (bound != m_surfaceViews.end())
    m_mappedViews.insert(bound->second);
}

void CWebBackendWayland::OnSurfaceUnmapped(CWaylandSurface& surface)
{
  std::unique_lock lock(m_critSection);
  const auto bound = m_surfaceViews.find(&surface);
  if (bound != m_surfaceViews.end())
    m_mappedViews.erase(bound->second);
}

void CWebBackendWayland::OnSurfaceDestroyed(CWaylandSurface& surface)
{
  std::unique_lock lock(m_critSection);
  const auto bound = m_surfaceViews.find(&surface);
  if (bound == m_surfaceViews.end())
    return;

  m_mappedViews.erase(bound->second);
  m_surfaceViews.erase(bound);
}

void CWebBackendWayland::OnSurfaceFrame(CWaylandSurface& surface,
                                        std::shared_ptr<CWaylandBuffer> buffer)
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  {
    std::unique_lock lock(m_critSection);
    const auto bound = m_surfaceViews.find(&surface);
    if (bound != m_surfaceViews.end() && bound->second == m_shownView)
      layer = m_pageLayer;
  }

  if (layer)
    layer->SetBuffer(PageBufferOf(std::move(buffer)));
  else
    buffer->Unlock();
}

// on the host thread, the only one the surfaces may be read on
void CWebBackendWayland::ShowCurrentBuffer(WebViewId view)
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  std::shared_ptr<CWaylandBuffer> buffer;
  {
    std::unique_lock lock(m_critSection);
    if (view != m_shownView || !m_pageLayer)
      return;
    for (const auto& [surface, bound] : m_surfaceViews)
    {
      if (bound == view && surface->IsMapped())
        buffer = surface->GetCurrentBuffer();
    }
    layer = m_pageLayer;
  }

  if (!buffer)
    return;
  buffer->Lock();
  layer->SetBuffer(PageBufferOf(std::move(buffer)));
}

void CWebBackendWayland::FrameMove()
{
  m_displayAsleep = DisplayAsleep();
  const WebViewId touched = m_touchActivity.exchange(INVALID_WEB_VIEW);
  if (touched != INVALID_WEB_VIEW)
    m_observer->OnViewInput(touched);
}

void CWebBackendWayland::OnClientExited(pid_t pid, int status)
{
  CLog::LogF(LOGINFO, "the web engine (pid {}) ended with status {}", pid, status);
  PostTask([this, views = EndEngine()]() { ReportViewsEnded(views); });
}

void CWebBackendWayland::OnHostEnded()
{
  CLog::LogF(LOGERROR, "the web host has stopped, so web views are unavailable");
  {
    std::unique_lock lock(m_critSection);
    m_hostEnded = true;
  }
  PostTask([this, views = EndEngine()]() { ReportViewsEnded(views); });
}

std::map<WebViewId, bool> CWebBackendWayland::EndEngine()
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  std::unique_lock lock(m_critSection);
  SetEngineState(EngineState::STOPPED);
  // the next engine starts with the settings as they are then
  m_staleRun.reset();
  m_pending.clear();
  m_viewports.clear();
  m_viewSizes.clear();
  layer = SetShownView(INVALID_WEB_VIEW);
  m_engineChanged.notifyAll();
  std::map<WebViewId, bool> ended = std::exchange(m_views, {});
  const std::map<WebViewId, WebViewSetup> next = std::exchange(m_nextViews, {});
  for (const auto& [view, setup] : next)
    ended.erase(view);
  if (std::exchange(m_startAfterEnd, false))
    StartEngine();
  for (const auto& [view, setup] : next)
    OpenView(view, setup);
  return ended;
}

void CWebBackendWayland::ReportViewsEnded(const std::map<WebViewId, bool>& views)
{
  for (const auto& [view, created] : views)
  {
    if (created)
      m_observer->OnViewClosed(view);
    else
      m_observer->OnViewUnavailable(view, "the web engine ended");
  }
}

void CWebBackendWayland::OnBridgeReady()
{
  std::unique_lock lock(m_critSection);
  // after the messages the engine sent before, its abilities among them
  PostTask([this, run = m_engineRun]() { SetEngineReady(run); });
}

void CWebBackendWayland::SetEngineReady(unsigned int run)
{
  std::unique_lock lock(m_critSection);
  if (m_engine != EngineState::STARTING || m_engineRun != run)
    return;

  CLog::LogF(LOGINFO, "the web engine is ready");
  const bool reported = std::exchange(m_abilitiesReported, true);
  if (!reported)
    m_abilities = {};
  SetEngineState(EngineState::READY);
  for (BridgeMessage& message : m_pending)
    m_host->BridgeSend(std::move(message));
  m_pending.clear();
  for (const std::string& profile : m_clears)
    m_channel.ClearStorage(profile);
  m_engineChanged.notifyAll();
  const std::map<std::string, std::string> lists = m_filterLists;
  const std::string client = m_engineClient;
  const bool stale = std::exchange(m_staleRun, std::nullopt) == run;
  lock.unlock();

  if (!reported)
  {
    CLog::LogF(LOGWARNING, "the web engine did not tell what it can do");
    SaveEngineAbilities(ENGINE_REPORT, client, {});
    m_observer->OnEngineAbilities({});
  }
  if (stale)
    m_observer->OnEngineStale();

  // a view that names a list waits in the engine until it comes
  for (const auto& [name, file] : lists)
    SendContentFilterList(name, file);
}

void CWebBackendWayland::OnBridgeViewBound(uint32_t view, CWaylandSurface& surface)
{
  std::unique_lock lock(m_critSection);
  m_surfaceViews[&surface] = view;
  if (surface.IsMapped())
    m_mappedViews.insert(view);
  SizeSurfaces();
}

void CWebBackendWayland::OnBridgeViewUnbound(uint32_t view)
{
  std::unique_lock lock(m_critSection);
  std::erase_if(m_surfaceViews, [view](const auto& bound) { return bound.second == view; });
  m_mappedViews.erase(view);
}

void CWebBackendWayland::OnBridgeMessage(BridgeMessage message)
{
  // std::function takes only copyable functions, and the descriptors move
  auto shared = std::make_shared<BridgeMessage>(std::move(message));
  PostTask([this, shared]() { Receive(*shared); });
}

void CWebBackendWayland::Receive(const BridgeMessage& message)
{
  std::optional<std::string> envelope =
      ReadWebChannelBody(message.envelope.fd, message.envelope.size);
  if (!envelope)
  {
    Reject("the envelope of a message cannot be read");
    return;
  }

  std::vector<std::string> bodies;
  for (const BridgeBody& body : message.bodies)
  {
    std::optional<std::string> data = ReadWebChannelBody(body.fd, body.size);
    if (!data)
    {
      Reject("a body of a message cannot be read");
      return;
    }
    bodies.push_back(std::move(*data));
  }

  WebChannelMessage received{std::move(*envelope), {}};
  received.bodies.assign(bodies.begin(), bodies.end());
  if (!m_channel.Receive(received, *this))
    Reject("a message breaks the rules of the channel");
}

void CWebBackendWayland::Reject(const std::string& reason)
{
  CLog::LogF(LOGERROR, "ending the web engine: {}", reason);
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return;

  m_host->BridgeReject(reason);
  BeginEngineEnd();
}

// with m_critSection held; what was sent for the engine ends with it, what comes until it has
// ended is for the next one
void CWebBackendWayland::BeginEngineEnd()
{
  if (m_engine == EngineState::STOPPED || m_engine == EngineState::ENDING)
    return;

  SetEngineState(EngineState::ENDING);
  m_pending.clear();
  m_host->TerminateClients();
}

void CWebBackendWayland::Process()
{
  while (!m_bStop)
  {
    for (const auto& task : TakeTasks())
    {
      if (m_bStop)
        break;
      task();
    }
  }
}

void CWebBackendWayland::PostTask(std::function<void()> task)
{
  std::unique_lock lock(m_taskSection);
  if (m_bStop)
    return;

  m_tasks.push_back(std::move(task));
  m_tasksQueued.notifyAll();
}

std::list<std::function<void()>> CWebBackendWayland::TakeTasks()
{
  std::unique_lock lock(m_taskSection);
  m_tasksQueued.wait(lock, [this] { return m_bStop || !m_tasks.empty(); });
  return std::exchange(m_tasks, {});
}

void CWebBackendWayland::StopTasks()
{
  std::unique_lock lock(m_taskSection);
  m_bStop = true;
  m_tasks.clear();
  m_tasksQueued.notifyAll();
}
