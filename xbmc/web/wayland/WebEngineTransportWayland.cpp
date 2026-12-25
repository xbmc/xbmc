/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebEngineTransportWayland.h"

#include "ServiceBroker.h"
#include "WebAudioServer.h"
#include "filesystem/Directory.h"
#include "filesystem/SpecialProtocol.h"
#include "kodi-web-audio.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "web/IWebBackend.h"
#include "web/WebRemoteKeys.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "platform/linux/waylandhost/WaylandBuffer.h"
#include "platform/linux/waylandhost/WaylandSurface.h"
#include "platform/posix/utils/FileHandle.h"
#include "platform/posix/utils/WebEngineChannelPosix.h"
#include "platform/posix/utils/WebEngineProgramPosix.h"

#if defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"
#include "windowing/gbm/drm/DRMUtils.h"

#include "platform/linux/input/LibInputSettings.h"

#include <sys/stat.h>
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
#include <iterator>
#include <tuple>

#include <linux/input-event-codes.h>
#include <sys/socket.h>
#include <unistd.h>
#include <xf86drm.h>

extern char** environ;

using namespace KODI;
using namespace KODI::WAYLANDHOST;

namespace
{

constexpr const char* AUDIO_SOCKET = "special://temp/webaudio.sock";

WaylandHostConfig HostConfig()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO resolution = gfx.GetResInfo();
  WaylandHostConfig config;
  config.width = resolution.iScreenWidth;
  config.height = resolution.iScreenHeight;
  config.refreshMilliHz = static_cast<int32_t>(std::lround(gfx.GetFPS() * 1000.0f));
#if defined(HAVE_GBM)
  if (auto* gbm = dynamic_cast<WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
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
  drmDevicePtr devices[16] = {};
  const int count = drmGetDevices2(0, devices, std::size(devices));
  for (int i = 0; i < count && config.renderDevicePath.empty(); ++i)
    if (devices[i]->available_nodes & (1 << DRM_NODE_RENDER))
      config.renderDevicePath = devices[i]->nodes[DRM_NODE_RENDER];
  if (count > 0)
    drmFreeDevices(devices, count);
  return config;
}

WINDOWING::PageBuffer PageBufferOf(std::shared_ptr<CWaylandBuffer> buffer)
{
  WINDOWING::PageBuffer page;
  page.kind = WINDOWING::PageBufferKind::DMA_BUF;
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
    CLog::Log(LOGDEBUG, "CWebEngineTransportWayland: cannot import from dma-heap {}: {}", heap,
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
    CLog::Log(LOGDEBUG, "CWebEngineTransportWayland: no framebuffer from dma-heap {}: {}", heap,
              strerror(errno));

  drm_gem_close close{};
  close.handle = handle;
  drmIoctl(drmFd, DRM_IOCTL_GEM_CLOSE, &close);
  return added;
}

std::string ScanoutDmaHeap(int drmFd, uint32_t width, uint32_t height)
{
  for (const std::string& heap : DmaHeaps())
    if (HeapScansOut(drmFd, heap, width, height))
      return heap;
  return {};
}
#endif

} // namespace

namespace KODI::WEB
{

std::optional<uint32_t> CWebEngineTransportWayland::EvdevButtonCode(WebPointerButton button)
{
  switch (button)
  {
    case WebPointerButton::PRIMARY:
      return BTN_LEFT;
    case WebPointerButton::AUXILIARY:
      return BTN_MIDDLE;
    case WebPointerButton::SECONDARY:
      return BTN_RIGHT;
    case WebPointerButton::BACK:
      return BTN_SIDE;
    case WebPointerButton::FORWARD:
      return BTN_EXTRA;
  }
  return {};
}

std::optional<uint32_t> CWebEngineTransportWayland::EvdevKeyCode(const WebInputKey& key)
{
  if (key.nativeScancode != 0)
    return key.nativeScancode;
  if (const auto remoteKey = WebRemoteKeyFor(key.sym))
    return WebRemoteKeyInputCode(*remoteKey);
  return {};
}

std::shared_ptr<IWebEngineTransport> CreateWebEngineTransport()
{
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_WEB_ENABLED))
    return nullptr;

  return std::make_shared<CWebEngineTransportWayland>();
}

#if defined(HAS_GLES)
class CWebEngineTransportWayland::CVideoLayer : public IWebVideoObserver
{
public:
  explicit CVideoLayer(CWebEngineTransportWayland& transport) : m_transport(transport)
  {
    m_server.SetObserver(this);
  }
  ~CVideoLayer() override { m_server.Stop(); }

  CWebVideoServer& Server() { return m_server; }

  void OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) override
  {
    m_transport.OnVideoFrame(frame, format);
  }
  void OnWebVideoClear() override { m_transport.OnVideoClear(); }
  void OnWebVideoRect(const CRect& rect) override { m_transport.OnVideoRect(rect); }

private:
  CWebEngineTransportWayland& m_transport;
  CWebVideoServer m_server;
};
#else
class CWebEngineTransportWayland::CVideoLayer
{
};
#endif

CWebEngineTransportWayland::CWebEngineTransportWayland() = default;
CWebEngineTransportWayland::~CWebEngineTransportWayland() = default;

void CWebEngineTransportWayland::SetObserver(IWebEngineTransportObserver& observer)
{
  m_observer = &observer;
}

bool CWebEngineTransportWayland::Start()
{
  m_directories.data = CSpecialProtocol::TranslatePath("special://profile/webdata");
  m_directories.config = CSpecialProtocol::TranslatePath("special://profile/webconfig");
  m_directories.state = CSpecialProtocol::TranslatePath("special://profile/webstate");
  m_directories.cache = CSpecialProtocol::TranslatePath(
      "special://temp/webcache/" +
      StringUtils::ToHexadecimal(KodiProfileKeyDigest().FinalizeRaw()));

  WaylandHostConfig config = HostConfig();
  if (config.renderDevicePath.empty())
  {
    CLog::LogF(LOGERROR, "no render device for the web engine");
    return false;
  }
  CLog::LogF(LOGINFO, "hosting {}x{} ({}x{} mm) at {} mHz on {}", config.width, config.height,
             config.physicalWidth, config.physicalHeight, config.refreshMilliHz,
             config.renderDevicePath);
  m_host =
      std::make_shared<CWaylandHost>(static_cast<IWaylandHostObserver&>(*this), std::move(config));
  if (!m_host->Start())
  {
    m_host.reset();
    return false;
  }
  auto audio = std::make_unique<CWebAudioServer>();
  if (audio->Start(CSpecialProtocol::TranslatePath(AUDIO_SOCKET)))
  {
    std::lock_guard lock(m_socketSection);
    m_audio = std::move(audio);
  }
  return true;
}

std::unique_ptr<IWebEngineChannel> CWebEngineTransportWayland::StartEngine(
    std::string program, std::map<std::string, std::string> environment, unsigned int run)
{
  for (const std::string& directory :
       {m_directories.data, m_directories.config, m_directories.state, m_directories.cache})
    if (!directory.empty())
      XFILE::CDirectory::Create(directory);

  const std::pair<const char*, const std::string*> baseDirectories[] = {
      {"XDG_DATA_HOME", &m_directories.data},
      {"XDG_CONFIG_HOME", &m_directories.config},
      {"XDG_STATE_HOME", &m_directories.state},
      {"XDG_CACHE_HOME", &m_directories.cache},
  };
  for (const auto& [name, directory] : baseDirectories)
    if (!directory->empty())
      environment.emplace(name, *directory);

  int waylandFds[2]{-1, -1};
  int channelFds[2]{-1, -1};
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, waylandFds) != 0 ||
      socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channelFds) != 0)
  {
    CLog::LogF(LOGERROR, "the web engine's connection failed: {}", strerror(errno));
    for (const int fd : waylandFds)
      if (fd >= 0)
        close(fd);
    for (const int fd : channelFds)
      if (fd >= 0)
        close(fd);
    return {};
  }

  environment.emplace("WAYLAND_SOCKET", std::to_string(UTILS::POSIX::FIRST_INHERITED_DESCRIPTOR));
  environment.emplace("KODI_WEB_CHANNEL",
                      std::to_string(UTILS::POSIX::FIRST_INHERITED_DESCRIPTOR + 1));
  auto channel = std::make_unique<UTILS::POSIX::CWebEngineChannelPosix>(
      channelFds[0], run, static_cast<IWebEngineChannelObserver&>(*this));
  channelFds[0] = -1;
  if (!channel->Start())
  {
    close(waylandFds[0]);
    close(waylandFds[1]);
    close(channelFds[1]);
    return {};
  }

  m_programRun = run;
  if (!m_program)
    m_program = std::make_unique<UTILS::POSIX::CWebEngineProgramPosix>(
        static_cast<IWebEngineProgramObserver&>(*this));
  m_program->Start(std::move(program), BuildProgramEnvironment(environ, environment),
                   {waylandFds[1], channelFds[1]});
  ServeClient(waylandFds[0]);
  return channel;
}

void CWebEngineTransportWayland::TerminateEngine()
{
  if (m_program)
    m_program->Terminate();
}

bool CWebEngineTransportWayland::EngineFilesReplaced() const
{
  return m_program && m_program->FilesReplaced();
}

void CWebEngineTransportWayland::Stop()
{
  if (m_host)
    m_host->Stop();
  m_program.reset();
  std::unique_ptr<CVideoLayer> videoLayer;
  std::unique_ptr<CWebAudioServer> audio;
  {
    std::lock_guard lock(m_socketSection);
    videoLayer = std::move(m_videoLayer);
    audio = std::move(m_audio);
  }
  videoLayer.reset();
  audio.reset();
  m_surfaceViews.clear();
  m_viewSizes.clear();
  m_host.reset();
}

bool CWebEngineTransportWayland::HasVideoLayer() const
{
  std::lock_guard lock(m_socketSection);
  return m_videoLayer != nullptr;
}

bool CWebEngineTransportWayland::HasAudio() const
{
  std::lock_guard lock(m_socketSection);
  return m_audio != nullptr;
}

bool CWebEngineTransportWayland::VideoLayerWanted() const
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  return AtomicDrm() && VideoOnPlane();
#else
  return false;
#endif
}

bool CWebEngineTransportWayland::VideoPlaneOfferChanged() const
{
  std::lock_guard lock(m_socketSection);
#if defined(HAVE_GBM) && defined(HAS_GLES)
  return !PlaneVideoFormats(AtomicDrm()).empty() != m_videoPlaneOffered;
#else
  return false;
#endif
}

void CWebEngineTransportWayland::UpdateVideoLayer(WebViewId view,
                                                  std::map<std::string, std::string>& environment)
{
  // Destroy the server after releasing the lock so its socket thread can re-enter the transport.
  std::unique_ptr<CVideoLayer> stoppedVideo;
  std::lock_guard lock(m_socketSection);
#if defined(HAVE_GBM) && defined(HAS_GLES)
  const auto drm = AtomicDrm();
  std::vector<std::pair<uint32_t, uint64_t>> formats = PlaneVideoFormats(drm);
  m_videoPlaneOffered = !formats.empty();
  if (formats.empty())
    stoppedVideo = std::move(m_videoLayer);
  else if (!m_videoLayer)
  {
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
      stoppedVideo = std::move(m_videoLayer);
    else if (view != INVALID_WEB_VIEW)
    {
      m_videoLayer->Server().SetVideoLayerView(view);
      m_videoLayer->Server().Accept();
    }
  }
  if (m_videoLayer)
    environment.emplace(KODI_WEB_VIDEO_ENV, m_videoLayer->Server().GetPath());
#else
  (void)view;
#endif
  if (m_audio)
    environment.emplace(KODI_WEB_AUDIO_ENV, m_audio->GetPath());
}

void CWebEngineTransportWayland::SetVideoLayerView(WebViewId view, bool granted)
{
#if defined(HAS_GLES)
  std::lock_guard lock(m_socketSection);
  if (!m_videoLayer)
    return;
  m_videoLayer->Server().SetVideoLayerView(granted ? view : INVALID_WEB_VIEW);
  if (granted)
    m_videoLayer->Server().Accept();
  else
    m_videoLayer->Server().Decline();
#else
  (void)view;
  (void)granted;
#endif
}

void CWebEngineTransportWayland::SetViewVideo(WebViewId view, std::string videoId)
{
#if defined(HAS_GLES)
  std::lock_guard lock(m_socketSection);
  if (m_videoLayer)
    m_videoLayer->Server().SetViewVideo(view, std::move(videoId));
#else
  (void)view;
  (void)videoId;
#endif
}

void CWebEngineTransportWayland::CloseVideoView(WebViewId view)
{
#if defined(HAS_GLES)
  std::lock_guard lock(m_socketSection);
  if (m_videoLayer)
    m_videoLayer->Server().CloseView(view);
#else
  (void)view;
#endif
}

void CWebEngineTransportWayland::EndVideoEngine()
{
#if defined(HAS_GLES)
  std::lock_guard lock(m_socketSection);
  if (m_videoLayer)
    m_videoLayer->Server().EndEngine();
#endif
}

void CWebEngineTransportWayland::OnVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format)
{
  m_observer->OnVideoFrame(frame, format);
}

void CWebEngineTransportWayland::OnVideoRect(const CRect& rect)
{
  m_observer->OnVideoRect(rect);
}

void CWebEngineTransportWayland::OnVideoClear()
{
  m_observer->OnVideoClear();
}

void CWebEngineTransportWayland::OnProgramExited(int status)
{
  m_observer->OnEngineProgramExited(m_programRun, status);
}

void CWebEngineTransportWayland::OnEngineChannelMessage(unsigned int run,
                                                        const WebChannelMessage& message)
{
  m_observer->OnEngineChannelMessage(run, message);
}

void CWebEngineTransportWayland::OnEngineChannelEnded(unsigned int run, bool violation)
{
  m_observer->OnEngineChannelEnded(run, violation);
}

WINDOWING::PageSource CWebEngineTransportWayland::GetPageSource() const
{
  return {{}, {WINDOWING::PageBufferKind::DMA_BUF}};
}

void CWebEngineTransportWayland::ServeClient(int fd)
{
  m_host->ServeClient(UTILS::POSIX::CFileHandle(fd));
}

void CWebEngineTransportWayland::SetOutputMode(int32_t width,
                                               int32_t height,
                                               int32_t refreshMilliHz)
{
  m_host->SetOutputMode(width, height, refreshMilliHz);
}

void CWebEngineTransportWayland::SetScanout(bool scanout)
{
  m_host->SetScanout(scanout);
}

void CWebEngineTransportWayland::FrameDone()
{
  m_host->FrameDone();
}

void CWebEngineTransportWayland::SetFocus(WebViewId view)
{
  m_host->BridgeFocusView(view);
}

void CWebEngineTransportWayland::SetViewSize(WebViewId view, int32_t width, int32_t height)
{
  m_host->Post(
      [this, view, width, height]
      {
        m_viewSizes[view] = {width, height};
        for (const auto& [surface, bound] : m_surfaceViews)
          if (bound == view)
            surface->SetSize(width, height);
      });
}

void CWebEngineTransportWayland::ShowCurrentBuffer(WebViewId view)
{
  m_host->Post(
      [this, view]
      {
        for (const auto& [surface, bound] : m_surfaceViews)
        {
          if (bound != view || !surface->IsMapped())
            continue;
          if (auto buffer = surface->GetCurrentBuffer())
          {
            buffer->Lock();
            m_observer->OnViewBuffer(view, PageBufferOf(std::move(buffer)));
          }
        }
      });
}

void CWebEngineTransportWayland::SendKey(const WebInputKey& key, bool down)
{
  if (const auto code = EvdevKeyCode(key))
    m_host->KeyboardKey(*code, down);
}

void CWebEngineTransportWayland::PointerMotion(int32_t x, int32_t y)
{
  m_host->PointerMotion(x, y);
}

void CWebEngineTransportWayland::PointerButton(WebPointerButton button, bool down)
{
  if (const auto code = EvdevButtonCode(button))
    m_host->PointerButton(*code, down);
}

void CWebEngineTransportWayland::PointerWheel(int32_t value120)
{
  m_host->PointerAxis(value120);
}

void CWebEngineTransportWayland::PointerLeave()
{
  m_host->PointerLeave();
}

void CWebEngineTransportWayland::TouchPoint(const WebTouchPoint& point, WebTouchAction action)
{
  switch (action)
  {
    case WebTouchAction::DOWN:
      m_host->TouchDown(point.id, point.x, point.y);
      break;
    case WebTouchAction::MOTION:
      m_host->TouchMotion(point.id, point.x, point.y);
      break;
    case WebTouchAction::UP:
      m_host->TouchUp(point.id);
      break;
  }
}

void CWebEngineTransportWayland::TouchFrame()
{
  m_host->TouchFrame();
}

void CWebEngineTransportWayland::TouchCancel()
{
  m_host->TouchCancel();
}

void CWebEngineTransportWayland::CommitText(std::string text)
{
  m_host->TextInputCommit(std::move(text));
}

void CWebEngineTransportWayland::ScrollCaret(int32_t x, int32_t y, int32_t pixels)
{
  m_host->PointerScroll(x, y, pixels);
}

void CWebEngineTransportWayland::OnSurfaceMapped(CWaylandSurface& surface)
{
  const auto it = m_surfaceViews.find(&surface);
  if (it != m_surfaceViews.end())
    m_observer->OnViewMapped(it->second, true);
}

void CWebEngineTransportWayland::OnSurfaceUnmapped(CWaylandSurface& surface)
{
  const auto it = m_surfaceViews.find(&surface);
  if (it != m_surfaceViews.end())
    m_observer->OnViewMapped(it->second, false);
}

void CWebEngineTransportWayland::OnSurfaceDestroyed(CWaylandSurface& surface)
{
  const auto it = m_surfaceViews.find(&surface);
  if (it == m_surfaceViews.end())
    return;
  m_observer->OnViewMapped(it->second, false);
  m_surfaceViews.erase(it);
}

void CWebEngineTransportWayland::OnSurfaceFrame(CWaylandSurface& surface,
                                                std::shared_ptr<CWaylandBuffer> buffer)
{
  const auto it = m_surfaceViews.find(&surface);
  if (it == m_surfaceViews.end())
  {
    buffer->Unlock();
    return;
  }
  m_observer->OnViewBuffer(it->second, PageBufferOf(std::move(buffer)));
}

void CWebEngineTransportWayland::OnClientConnectionEnded()
{
  m_observer->OnClientConnectionEnded();
}

void CWebEngineTransportWayland::OnHostEnded()
{
  m_observer->OnTransportEnded();
}

void CWebEngineTransportWayland::OnBridgeViewBound(uint32_t view, CWaylandSurface& surface)
{
  m_surfaceViews[&surface] = view;
  const auto size = m_viewSizes.find(view);
  if (size != m_viewSizes.end())
    surface.SetSize(size->second.first, size->second.second);
  if (surface.IsMapped())
    m_observer->OnViewMapped(view, true);
  m_observer->OnViewBound(view);
}

void CWebEngineTransportWayland::OnBridgeViewUnbound(uint32_t view)
{
  std::erase_if(m_surfaceViews, [view](const auto& entry) { return entry.second == view; });
  m_viewSizes.erase(view);
  m_observer->OnViewUnbound(view);
}

void CWebEngineTransportWayland::OnTextInputEnabled(const TextInputState& state)
{
  OnTextInputUpdated(state);
}

void CWebEngineTransportWayland::OnTextInputUpdated(const TextInputState& state)
{
  m_observer->OnTextInputState(WebTextInputState{
      state.enabled, state.surrounding, state.cursor, state.anchor, state.hint, state.purpose,
      state.caretX, state.caretY, state.caretWidth, state.caretHeight});
}

void CWebEngineTransportWayland::OnTextInputDisabled()
{
  m_observer->OnTextInputState(std::nullopt);
}

} // namespace KODI::WEB
