/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebHostWayland.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "WebAudioServer.h"
#include "WebVideoBuffer.h"
#include "WebVideoServer.h"
#include "filesystem/Directory.h"
#include "filesystem/SpecialProtocol.h"
#include "kodi-web-audio.h"
#include "kodi-web-video.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "platform/linux/waylandhost/WaylandBuffer.h"
#include "platform/linux/waylandhost/WaylandSurface.h"

#if defined(HAVE_GBM) && defined(HAS_GLES)
#include "WebLayerBridge.h"
#endif

#if defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"
#include "windowing/gbm/drm/DRMUtils.h"

#include "platform/linux/input/LibInputSettings.h"
#endif

#if defined(HAVE_GBM) && defined(HAS_GLES) && defined(HAVE_LINUX_DMA_HEAP)
#include "utils/DMAHeapBufferObject.h"

#include <drm_fourcc.h>
#include <xf86drmMode.h>
#endif

#if defined(HAVE_WAYLAND)
#include "windowing/wayland/WinSystemWayland.h"
#endif

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <functional>
#include <limits>
#include <tuple>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xf86drm.h>

using namespace KODI::WEB;
using namespace KODI::WAYLANDHOST;

namespace
{

constexpr const char* AUDIO_SOCKET = "special://temp/webaudio.sock";
constexpr const char* VIDEO_SOCKET = "special://temp/webvideo.sock";
constexpr const char* CACHE_TEMP = "special://temp/webcache";
constexpr const char* CACHE_KEPT = "special://profile/webcache";

bool HasPhysicalKeyboard()
{
#if defined(HAVE_GBM)
  if (auto* gbm =
          dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
    return gbm->HasKeyboard();
#endif
  return false;
}

// web frames are DRM PRIME buffers, which only the GLES renderers of GBM and Wayland take
bool WindowingShowsWebFrames()
{
#if defined(HAS_GLES)
#if defined(HAVE_GBM)
  if (dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
    return true;
#endif
#if defined(HAVE_WAYLAND)
  if (dynamic_cast<KODI::WINDOWING::WAYLAND::CWinSystemWayland*>(CServiceBroker::GetWinSystem()))
    return true;
#endif
#endif
  return false;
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

// pages show their video on a display plane where Kodi shows its own video on one
bool VideoOnPlane()
{
  constexpr int PRIME_RENDER_DIRECT = 0;
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
             CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER) == PRIME_RENDER_DIRECT;
}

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

// a screen-sized NV12 frame, as web video brings: a smaller one may be contiguous from any heap
bool HeapScansOut(int drmFd, const std::string& heap, uint32_t width, uint32_t height)
{
  CDMAHeapBufferObject buffer(DMA_HEAP_DIR + heap);
  const uint32_t lumaSize = width * height;
  if (!buffer.CreateBufferObject(static_cast<uint64_t>(lumaSize) + lumaSize / 2))
    return false;

  uint32_t handle = 0;
  if (drmPrimeFDToHandle(drmFd, buffer.GetFd(), &handle) < 0)
  {
    CLog::Log(LOGDEBUG, "CWebHostWayland::{}: cannot import from {}: {}", __FUNCTION__, heap,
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
    CLog::Log(LOGDEBUG, "CWebHostWayland::{}: no framebuffer from {}: {}", __FUNCTION__, heap,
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

uint32_t EvdevButton(KODI::MOUSE::BUTTON_ID button)
{
  switch (button)
  {
    case KODI::MOUSE::BUTTON_ID::LEFT:
      return BTN_LEFT;
    case KODI::MOUSE::BUTTON_ID::RIGHT:
      return BTN_RIGHT;
    case KODI::MOUSE::BUTTON_ID::MIDDLE:
      return BTN_MIDDLE;
    case KODI::MOUSE::BUTTON_ID::BUTTON4:
      return BTN_SIDE;
    case KODI::MOUSE::BUTTON_ID::BUTTON5:
      return BTN_EXTRA;
    default:
      return 0;
  }
}

KODI::WEB::TextInputState TextInputOf(const KODI::WAYLANDHOST::TextInputState& state)
{
  return {state.surrounding, state.IsHidden(), state.caretX,
          state.caretY,      state.caretWidth, state.caretHeight};
}

} // unnamed namespace

std::unique_ptr<IWebHost> KODI::WEB::CreateWebHost()
{
  return std::make_unique<CWebHostWayland>();
}

CWebHostWayland::CWebHostWayland() : m_pool(std::make_shared<CWebVideoBufferPool>())
{
}

CWebHostWayland::~CWebHostWayland()
{
  Stop();
}

bool CWebHostWayland::Start(IWebHostObserver& observer, const WebOutputMode& mode)
{
  WaylandHostConfig config;
  config.width = mode.width;
  config.height = mode.height;
  config.refreshMilliHz = mode.refreshMilliHz;

#if defined(HAVE_GBM)
  if (auto* gbm = dynamic_cast<WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
  {
    if (auto drm = gbm->GetDrm())
      config.renderDevicePath = drm->GetRenderDevicePath();
    config.keyboardLayout = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
        CLibInputSettings::SETTING_INPUT_LIBINPUTKEYBOARDLAYOUT);
    std::tie(config.physicalWidth, config.physicalHeight) = gbm->GetPhysicalSize();
  }
#endif
  if (config.renderDevicePath.empty())
    config.renderDevicePath = FirstRenderNode();
  if (config.renderDevicePath.empty())
  {
    CLog::Log(LOGERROR, "CWebHostWayland::{}: no render device for the clients", __FUNCTION__);
    return false;
  }

  CLog::Log(LOGINFO, "CWebHostWayland::{}: hosting {}x{} ({}x{} mm) at {} mHz on {}", __FUNCTION__,
            config.width, config.height, config.physicalWidth, config.physicalHeight,
            config.refreshMilliHz, config.renderDevicePath);

  m_observer = &observer;
  m_host = std::make_unique<CWaylandHost>(*this, std::move(config));
  if (!m_host->Start())
  {
    m_host.reset();
    return false;
  }

  m_audio = std::make_unique<CWebAudioServer>();
  if (!m_audio->Start(CSpecialProtocol::TranslatePath(AUDIO_SOCKET)))
    m_audio.reset();
  return true;
}

void CWebHostWayland::Stop()
{
  if (!m_host)
    return;

  m_host->Stop();
  m_host.reset();
  m_audio.reset();
  m_video.reset();
  m_views.clear();
  m_surfaces.clear();
  // holds responses to the requests of the Kodi profile that was in use
  if (XFILE::CDirectory::Exists(CACHE_TEMP))
    XFILE::CDirectory::RemoveRecursive(CACHE_TEMP);
}

bool CWebHostWayland::HasCapability(WebCapability capability) const
{
  switch (capability)
  {
    case WebCapability::VIEW_FRAMES:
      return WindowingShowsWebFrames();
    case WebCapability::PHYSICAL_KEYBOARD:
      return HasPhysicalKeyboard();
    case WebCapability::VIDEO_ON_PLANE:
      return m_video != nullptr && !m_video->HasDeclined();
  }
  return false;
}

bool CWebHostWayland::IsValidName(const std::string& name) const
{
  return CWaylandHost::IsValidWebProfile(name);
}

// the client finds a video socket only while pages' video goes to a display plane
void CWebHostWayland::UpdateVideo()
{
  if (!VideoOnPlane())
  {
    m_video.reset();
    return;
  }
  if (m_video)
    return;

#if defined(HAVE_GBM) && defined(HAS_GLES)
  // display planes take part in atomic commits only
  auto* gbm = dynamic_cast<WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (!gbm || !std::dynamic_pointer_cast<WINDOWING::GBM::CDRMAtomic>(gbm->GetDrm()))
    return;

  std::function<std::string()> dmaHeap;
#if defined(HAVE_LINUX_DMA_HEAP)
  const RESOLUTION_INFO mode = gbm->GetDrm()->GetCurrentMode();
  dmaHeap = [drm = gbm->GetDrm(), width = static_cast<uint32_t>(mode.iScreenWidth),
             height = static_cast<uint32_t>(mode.iScreenHeight)]
  { return ScanoutDmaHeap(drm->GetFileDescriptor(), width, height); };
#endif

  m_video = std::make_unique<CWebVideoServer>();
  if (!m_video->Start(CSpecialProtocol::TranslatePath(VIDEO_SOCKET),
                      gbm->GetDrm()->GetVideoFormats(), std::move(dmaHeap)))
  {
    m_video.reset();
    return;
  }
  m_video->SetObserver(m_videoObserver);
#endif
}

void CWebHostWayland::StartEngine(const std::string& cdmDirectory)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  UpdateVideo();
  // a disk cache in Kodi's profile writes to its storage as pages load, so
  // it is kept only while the user asks for one
  const bool diskCache = settings->GetBool(CSettings::SETTING_WEB_DISKCACHE);
  if (!diskCache && XFILE::CDirectory::Exists(CACHE_KEPT))
    XFILE::CDirectory::RemoveRecursive(CACHE_KEPT);
  // the client keeps profile data under XDG_DATA_HOME; Kodi's profile is
  // where it survives restarts and follows the Kodi profile in use
  std::map<std::string, std::string> env{
      {"WPE_PLATFORM", "wayland"},
      {"XDG_DATA_HOME", CSpecialProtocol::TranslatePath("special://profile/webdata")},
      {"XDG_CACHE_HOME", CSpecialProtocol::TranslatePath(diskCache ? CACHE_KEPT : CACHE_TEMP)},
      {"KODI_WEBVIEW_DISK_CACHE", diskCache ? "1" : "0"}};
  // the client's audio sinks play through Kodi's audio engine
  if (m_audio)
    env.emplace(KODI_WEB_AUDIO_ENV, m_audio->GetPath());
  // the client's video sinks show their frames on a display plane
  if (m_video)
    env.emplace(KODI_WEB_VIDEO_ENV, m_video->GetPath());
  // pages decrypt with the CDM that inputstream.adaptive installed
  if (!cdmDirectory.empty())
    env.emplace("KODI_WEB_CDM_DIR", cdmDirectory);
  m_host->SpawnClient({settings->GetString(CSettings::SETTING_WEB_CLIENTCOMMAND)}, std::move(env));
}

void CWebHostWayland::StopEngine()
{
  m_host->TerminateClients();
}

bool CWebHostWayland::EngineOutdated() const
{
  return (m_video != nullptr) != VideoOnPlane();
}

void CWebHostWayland::WantView(const std::string& profile, const std::string& uplink)
{
  m_host->WebWantView(profile, uplink);
}

void CWebHostWayland::CloseView(const std::string& profile)
{
  m_host->Post([this, profile] { ForgetView(profile); });
  m_host->WebViewClose(profile);
}

void CWebHostWayland::ForgetView(const std::string& profile)
{
  const auto view = m_views.find(profile);
  if (view == m_views.end())
    return;

  m_surfaces.erase(view->second);
  m_views.erase(view);
}

void CWebHostWayland::ClearProfile(const std::string& profile)
{
  m_host->WebClearProfile(profile);
}

void CWebHostWayland::SetUserAgent(const std::string& profile, const std::string& userAgent)
{
  m_host->WebViewSetUserAgent(profile, userAgent);
}

void CWebHostWayland::SetViewport(const std::string& profile, uint32_t width, uint32_t height)
{
  m_host->WebViewSetViewport(profile, width, height);
}

void CWebHostWayland::SetSoftwareVideoDecoding(const std::string& profile, bool allowed)
{
  m_host->WebViewSetSoftwareVideoDecoding(profile, allowed);
}

bool CWebHostWayland::AddUserScript(const std::string& profile,
                                    const std::string& name,
                                    const std::string& path)
{
  return AddFile(profile, name, path, true);
}

bool CWebHostWayland::AddContentFilter(const std::string& profile,
                                       const std::string& name,
                                       const std::string& path)
{
  return AddFile(profile, name, path, false);
}

bool CWebHostWayland::AddFile(const std::string& profile,
                              const std::string& name,
                              const std::string& path,
                              bool script)
{
  UTILS::POSIX::CFileHandle fd(
      open(CSpecialProtocol::TranslatePath(path).c_str(), O_RDONLY | O_CLOEXEC));
  struct stat st = {};
  if (!fd || fstat(fd, &st) != 0)
  {
    CLog::Log(LOGERROR, "CWebHostWayland::{}: cannot read {}: {}", __FUNCTION__, path,
              strerror(errno));
    return false;
  }

  if (st.st_size > std::numeric_limits<uint32_t>::max())
  {
    CLog::Log(LOGERROR, "CWebHostWayland::{}: {} has {} bytes, more than the web client takes",
              __FUNCTION__, path, st.st_size);
    return false;
  }

  const auto size = static_cast<uint32_t>(st.st_size);
  if (script)
    m_host->WebViewAddUserScript(profile, name, std::move(fd), size);
  else
    m_host->WebViewAddContentFilter(profile, name, std::move(fd), size);
  return true;
}

void CWebHostWayland::AddContentFilterList(const std::string& profile, const std::string& name)
{
  m_host->WebViewAddContentFilterList(profile, name);
}

void CWebHostWayland::SetContentFilterList(const std::string& name, const std::string& path)
{
  m_host->WebSetContentFilterList(name, path);
}

void CWebHostWayland::SetLayoutDirection(bool rightToLeft)
{
  m_host->WebSetLayoutDirection(rightToLeft);
}

void CWebHostWayland::LoadUrl(const std::string& profile, const std::string& url)
{
  m_host->WebViewLoadUrl(profile, url);
}

void CWebHostWayland::Navigate(const std::string& profile, WebNavigation action)
{
  switch (action)
  {
    case WebNavigation::BACK:
      m_host->WebViewNavigate(profile, WAYLANDHOST::WebNavigation::BACK);
      break;
    case WebNavigation::FORWARD:
      m_host->WebViewNavigate(profile, WAYLANDHOST::WebNavigation::FORWARD);
      break;
    case WebNavigation::RELOAD:
      m_host->WebViewNavigate(profile, WAYLANDHOST::WebNavigation::RELOAD);
      break;
    case WebNavigation::STOP:
      m_host->WebViewNavigate(profile, WAYLANDHOST::WebNavigation::STOP);
      break;
  }
}

void CWebHostWayland::SetActive(const std::string& profile, bool active)
{
  m_host->WebViewSetActive(profile, active);
}

void CWebHostWayland::SetOutputMode(const WebOutputMode& mode)
{
  m_host->SetOutputMode(mode.width, mode.height, mode.refreshMilliHz);
}

void CWebHostWayland::FrameDone()
{
  m_host->FrameDone();
}

CVideoBuffer* CWebHostWayland::ShareFrame(CVideoBuffer* frame)
{
  std::shared_ptr<CWaylandBuffer> buffer = static_cast<CWebVideoBuffer*>(frame)->GetBuffer();
  buffer->Lock();

  auto* shared = static_cast<CWebVideoBuffer*>(m_pool->Get());
  shared->SetBuffer(std::move(buffer));
  return shared;
}

void CWebHostWayland::Key(const XBMC_keysym& key, bool pressed)
{
  m_host->KeyboardKey(key.scancode, pressed);
}

void CWebHostWayland::PointerMotion(int32_t x, int32_t y)
{
  m_host->PointerMotion(x, y);
}

void CWebHostWayland::PointerButton(MOUSE::BUTTON_ID button, bool pressed)
{
  if (const uint32_t evdevButton = EvdevButton(button))
    m_host->PointerButton(evdevButton, pressed);
}

void CWebHostWayland::PointerAxis(int32_t value120)
{
  m_host->PointerAxis(value120);
}

void CWebHostWayland::PointerScroll(int32_t x, int32_t y, int32_t pixels)
{
  m_host->PointerScroll(x, y, pixels);
}

void CWebHostWayland::PointerLeave()
{
  m_host->PointerLeave();
}

void CWebHostWayland::TouchDown(int32_t id, int32_t x, int32_t y)
{
  m_host->TouchDown(id, x, y);
}

void CWebHostWayland::TouchMotion(int32_t id, int32_t x, int32_t y)
{
  m_host->TouchMotion(id, x, y);
}

void CWebHostWayland::TouchUp(int32_t id)
{
  m_host->TouchUp(id);
}

void CWebHostWayland::TouchFrame()
{
  m_host->TouchFrame();
}

void CWebHostWayland::TouchCancel()
{
  m_host->TouchCancel();
}

void CWebHostWayland::TextInputCommit(const std::string& text)
{
  m_host->TextInputCommit(text);
}

void CWebHostWayland::SetVideoObserver(IWebVideoObserver* observer)
{
  m_videoObserver = observer;
  if (m_video)
    m_video->SetObserver(observer);
}

void CWebHostWayland::DeclineVideo()
{
  if (m_video)
    m_video->Decline();
}

std::shared_ptr<IWebPresenter> CWebHostWayland::CreatePresenter()
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  auto* gbm = dynamic_cast<WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  auto drm = gbm ? std::dynamic_pointer_cast<WINDOWING::GBM::CDRMAtomic>(gbm->GetDrm()) : nullptr;
  if (!drm)
    return nullptr;

  auto bridge = std::make_shared<CWebLayerBridge>(drm);
  gbm->RegisterVideoLayerBridge(bridge);
  return bridge;
#else
  return nullptr;
#endif
}

void CWebHostWayland::OnSurfaceMapped(CWaylandSurface& surface)
{
  CLog::Log(LOGINFO, "CWebHostWayland::{}: a client surface is up", __FUNCTION__);
}

void CWebHostWayland::OnSurfaceUnmapped(CWaylandSurface& surface)
{
  const auto entry = m_surfaces.find(&surface);
  if (entry != m_surfaces.end())
    m_observer->OnViewUnmapped(entry->second);
}

void CWebHostWayland::OnSurfaceDestroyed(CWaylandSurface& surface)
{
  const auto entry = m_surfaces.find(&surface);
  if (entry == m_surfaces.end())
    return;

  const std::string profile = entry->second;
  m_surfaces.erase(entry);
  const auto view = m_views.find(profile);
  if (view == m_views.end() || view->second != &surface)
    return;

  view->second = nullptr;
  m_observer->OnViewLost(profile);
}

void CWebHostWayland::OnSurfaceFrame(CWaylandSurface& surface,
                                     std::shared_ptr<CWaylandBuffer> buffer)
{
  const auto entry = m_surfaces.find(&surface);
  const auto view = entry == m_surfaces.end() ? m_views.end() : m_views.find(entry->second);
  if (view == m_views.end() || view->second != &surface)
  {
    buffer->Unlock();
    return;
  }

  auto* frame = static_cast<CWebVideoBuffer*>(m_pool->Get());
  frame->SetBuffer(std::move(buffer));
  m_observer->OnViewFrame(view->first, frame);
}

void CWebHostWayland::OnClientExited(pid_t pid, int status)
{
  m_views.clear();
  m_surfaces.clear();
  m_observer->OnEngineExited(pid >= 0,
                             StringUtils::Format("(pid {}) exited with status {}", pid, status));
}

void CWebHostWayland::OnWebClientReady()
{
  m_observer->OnEngineReady();
}

void CWebHostWayland::OnWebViewCreated(const std::string& profile, CWaylandSurface& surface)
{
  m_views[profile] = &surface;
  m_surfaces[&surface] = profile;
  m_observer->OnViewCreated(profile);
}

void CWebHostWayland::OnWebViewUnavailable(const std::string& profile, const std::string& message)
{
  m_observer->OnViewUnavailable(profile, message);
}

void CWebHostWayland::OnWebFilterListPrepared(const std::string& name, bool prepared)
{
  m_observer->OnFilterListPrepared(name, prepared);
}

void CWebHostWayland::OnWebFilterListProgress(const std::string& name,
                                              uint32_t stage,
                                              uint32_t done,
                                              uint32_t total)
{
  if (stage == static_cast<uint32_t>(WAYLANDHOST::WebFilterListStage::CONVERT))
    m_observer->OnFilterListProgress(name, WebFilterListStage::CONVERT, done, total);
  else if (stage == static_cast<uint32_t>(WAYLANDHOST::WebFilterListStage::COMPILE))
    m_observer->OnFilterListProgress(name, WebFilterListStage::COMPILE, done, total);
}

void CWebHostWayland::OnWebProfileCleared(const std::string& profile)
{
  m_observer->OnProfileCleared(profile);
}

void CWebHostWayland::OnWebViewUrl(const std::string& profile, const std::string& url)
{
  m_observer->OnViewUrl(profile, url);
}

void CWebHostWayland::OnWebViewTitle(const std::string& profile, const std::string& title)
{
  m_observer->OnViewTitle(profile, title);
}

void CWebHostWayland::OnWebViewProgress(const std::string& profile, uint32_t percent)
{
  m_observer->OnViewProgress(profile, percent);
}

void CWebHostWayland::OnWebViewNavigationState(const std::string& profile,
                                               bool canGoBack,
                                               bool canGoForward)
{
  m_observer->OnViewNavigationState(profile, canGoBack, canGoForward);
}

void CWebHostWayland::OnWebViewError(const std::string& profile,
                                     uint32_t code,
                                     const std::string& message)
{
  switch (static_cast<WAYLANDHOST::WebViewError>(code))
  {
    case WAYLANDHOST::WebViewError::LOAD_FAILED:
      m_observer->OnViewError(profile, WebViewError::LOAD_FAILED, message);
      break;
    case WAYLANDHOST::WebViewError::TLS_FAILED:
      m_observer->OnViewError(profile, WebViewError::TLS_FAILED, message);
      break;
    case WAYLANDHOST::WebViewError::ENGINE_CRASHED:
      m_observer->OnViewError(profile, WebViewError::ENGINE_CRASHED, message);
      break;
    case WAYLANDHOST::WebViewError::UNRESPONSIVE:
      m_observer->OnViewError(profile, WebViewError::UNRESPONSIVE, message);
      break;
    case WAYLANDHOST::WebViewError::CONFIG_FAILED:
      m_observer->OnViewError(profile, WebViewError::CONFIG_FAILED, message);
      break;
    default:
      break;
  }
}

void CWebHostWayland::OnWebViewExit(const std::string& profile)
{
  m_observer->OnViewExit(profile);
}

void CWebHostWayland::OnWebViewMediaState(const std::string& profile,
                                          bool video,
                                          bool audio,
                                          bool paused)
{
  m_observer->OnViewMediaState(profile, video, audio, paused);
}

void CWebHostWayland::OnWebViewDestroyed(const std::string& profile)
{
  ForgetView(profile);
  m_observer->OnViewDestroyed(profile);
}

void CWebHostWayland::OnWebViewTextFieldActivated(const std::string& profile,
                                                  const std::string& text)
{
  m_observer->OnTextFieldActivated(profile, text);
}

void CWebHostWayland::OnTextInputEnabled(const WAYLANDHOST::TextInputState& state)
{
  m_observer->OnTextInputEnabled(TextInputOf(state));
}

void CWebHostWayland::OnTextInputUpdated(const WAYLANDHOST::TextInputState& state)
{
  m_observer->OnTextInputUpdated(TextInputOf(state));
}

void CWebHostWayland::OnTextInputDisabled()
{
  m_observer->OnTextInputDisabled();
}
