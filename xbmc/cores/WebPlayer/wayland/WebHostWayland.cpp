/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebHostWayland.h"

#include "ServiceBroker.h"
#include "WebAudioServer.h"
#include "WebVideoBuffer.h"
#include "filesystem/Directory.h"
#include "filesystem/SpecialProtocol.h"
#include "kodi-web-audio.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include "platform/linux/waylandhost/WaylandBuffer.h"
#include "platform/linux/waylandhost/WaylandSurface.h"

#if defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMUtils.h"

#include "platform/linux/input/LibInputSettings.h"
#endif

#if defined(HAVE_WAYLAND)
#include "windowing/wayland/WinSystemWayland.h"
#endif

#include <cerrno>
#include <cstring>
#include <limits>
#include <tuple>
#include <utility>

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
  m_views.clear();
  m_surfaces.clear();
}

bool CWebHostWayland::HasCapability(WebCapability capability) const
{
  switch (capability)
  {
    case WebCapability::VIEW_FRAMES:
      return WindowingShowsWebFrames();
    case WebCapability::PHYSICAL_KEYBOARD:
      return HasPhysicalKeyboard();
  }
  return false;
}

bool CWebHostWayland::IsValidName(const std::string& name) const
{
  return CWaylandHost::IsValidWebProfile(name);
}

void CWebHostWayland::StartEngine(const std::string& cdmDirectory)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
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
  // pages decrypt with the CDM that inputstream.adaptive installed
  if (!cdmDirectory.empty())
    env.emplace("KODI_WEB_CDM_DIR", cdmDirectory);
  m_host->SpawnClient({settings->GetString(CSettings::SETTING_WEB_CLIENTCOMMAND)}, std::move(env));
}

void CWebHostWayland::StopEngine()
{
  m_host->TerminateClients();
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

void CWebHostWayland::SetUserAgent(const std::string& profile, const std::string& userAgent)
{
  m_host->WebViewSetUserAgent(profile, userAgent);
}

void CWebHostWayland::SetViewport(const std::string& profile, uint32_t width, uint32_t height)
{
  m_host->WebViewSetViewport(profile, width, height);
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
