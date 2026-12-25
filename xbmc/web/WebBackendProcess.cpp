/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebBackendProcess.h"

#include "ServiceBroker.h"
#include "addons/AddonVersion.h"
#include "addons/WebEngine.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/InputManager.h"
#include "input/keyboard/Key.h"
#include "input/mouse/MouseTypes.h"
#include "input/touch/generic/GenericTouchInputHandler.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/log.h"
#include "web/WebCdm.h"
#include "web/WebKeyRouter.h"
#include "web/WebPageGeometry.h"
#include "web/WebRemoteKeys.h"
#include "web/filters/ContentRuleMatcher.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#include "windowing/XBMC_events.h"

#include <cmath>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

using namespace KODI::WEB;

namespace
{

constexpr const char* ENGINE_REPORT = "special://profile/webengine.json";

uint32_t RemoteNativeScancode(WebRemoteKey key)
{
#if defined(TARGET_LINUX)
  return WebRemoteKeyInputCode(key);
#else
  return 0;
#endif
}

// keys pressed with these are shortcuts of Kodi rather than keys of a remote
constexpr int COMBINATION_MODIFIERS =
    XBMCKMOD_CTRL | XBMCKMOD_ALT | XBMCKMOD_SHIFT | XBMCKMOD_META | XBMCKMOD_SUPER;

// one step of a mouse wheel, by the definition of wl_pointer.axis_value120
constexpr int32_t WHEEL_STEP_VALUE120 = 120;

std::optional<WebPointerButton> PointerButtonOf(KODI::MOUSE::BUTTON_ID button)
{
  switch (button)
  {
    case KODI::MOUSE::BUTTON_ID::LEFT:
      return WebPointerButton::PRIMARY;
    case KODI::MOUSE::BUTTON_ID::MIDDLE:
      return WebPointerButton::AUXILIARY;
    case KODI::MOUSE::BUTTON_ID::RIGHT:
      return WebPointerButton::SECONDARY;
    case KODI::MOUSE::BUTTON_ID::BUTTON4:
      return WebPointerButton::BACK;
    case KODI::MOUSE::BUTTON_ID::BUTTON5:
      return WebPointerButton::FORWARD;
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

std::optional<WebEngineProgram> ActiveEngineProgram()
{
  const auto engine = ADDON::GetActiveWebEngine();
  if (!engine)
    return {};
  return WebEngineProgram{engine->ExecutablePath(), engine->ID(), engine->Version().asString()};
}

} // unnamed namespace

std::unique_ptr<IWebBackend> KODI::WEB::CreateWebBackendForEngine(
    const std::string& executablePath,
    const std::function<std::shared_ptr<IWebEngineTransport>()>& transportFactory,
    const std::function<std::unique_ptr<IWebBackend>()>& platformBackendFactory)
{
  if (!executablePath.empty() && transportFactory)
  {
    if (auto transport = transportFactory())
      return std::make_unique<CWebBackendProcess>(std::move(transport));
  }

  return platformBackendFactory ? platformBackendFactory() : nullptr;
}

std::unique_ptr<IWebBackend> KODI::WEB::CreateWebBackend()
{
  const auto engine = ADDON::GetActiveWebEngine();
  const std::string executablePath = engine ? engine->ExecutablePath() : "";

  std::function<std::shared_ptr<IWebEngineTransport>()> transportFactory;
#if defined(HAS_WEB_ENGINE_TRANSPORT)
  transportFactory = CreateWebEngineTransport;
#endif
  std::function<std::unique_ptr<IWebBackend>()> platformBackendFactory;
#if defined(HAS_PLATFORM_WEB_BACKEND)
  platformBackendFactory = CreatePlatformWebBackend;
#endif
  return CreateWebBackendForEngine(executablePath, transportFactory, platformBackendFactory);
}

CWebBackendProcess::CWebBackendProcess(
    std::shared_ptr<IWebEngineTransport> transport,
    std::function<std::optional<WebEngineProgram>()> engineLookup)
  : CThread("WebBackendProcess"),
    m_transport(std::move(transport)),
    m_engineLookup(engineLookup ? std::move(engineLookup) : ActiveEngineProgram)
{
  m_transport->SetObserver(*this);
}

CWebBackendProcess::~CWebBackendProcess()
{
  Stop();
}

bool CWebBackendProcess::Start(IWebBackendObserver& observer)
{
  std::optional<WebEngineAbilities> reported;
  if (const auto engine = m_engineLookup())
    reported = LoadEngineAbilities(ENGINE_REPORT, engine->addonId, engine->version);
  if (reported)
    CLog::LogF(LOGINFO, "the web engine reported last as {}", reported->engine);

  m_observer = &observer;
  const RESOLUTION_INFO resolution = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  m_width = static_cast<float>(resolution.iScreenWidth);
  m_height = static_cast<float>(resolution.iScreenHeight);
  if (!m_transport->Start())
    return false;

  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);
  CServiceBroker::GetWinSystem()->Register(this);
  CServiceBroker::GetInputManager().RegisterKeyboardEventHandler(this);
  CServiceBroker::GetInputManager().RegisterMouseDriverHandler(this);
  CGenericTouchInputHandler::GetInstance().RegisterEventHandler(this);
  CServiceBroker::GetSettingsComponent()->GetSettings()->RegisterCallback(
      this, {CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER, CSettings::SETTING_WEB_ENGINE});

  std::unique_lock lock(m_critSection);
  m_started = true;
  m_abilities = reported.value_or(WebEngineAbilities{});
  Create();
  return true;
}

void CWebBackendProcess::Stop()
{
  if (!EndStarted())
    return;

  CGenericTouchInputHandler::GetInstance().UnregisterEventHandler(this);
  CServiceBroker::GetInputManager().UnregisterMouseDriverHandler(this);
  CServiceBroker::GetInputManager().UnregisterKeyboardEventHandler(this);
  CServiceBroker::GetSettingsComponent()->GetSettings()->UnregisterCallback(this);
  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
  CServiceBroker::GetWinSystem()->Unregister(this);
  m_transport->Stop();
  StopTasks();
  StopThread(true);
  if (m_channelConnection)
    m_channelConnection->Close();
  m_channelConnection.reset();
  m_observer = nullptr;
}

bool CWebBackendProcess::EndStarted()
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
  m_takesKeys.clear();
  m_videoLayerView = INVALID_WEB_VIEW;
  layer = SetShownView(INVALID_WEB_VIEW);
  m_engineChanged.notifyAll();
  return true;
}

bool CWebBackendProcess::HasCapability(WebCapability capability) const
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
      return m_transport->HasAudio() && m_abilities.audioToKodi;
  }
  return false;
}

// whether the window system shows page video on its video layer, as the user chose, is the view
// manager's to know
bool CWebBackendProcess::VideoLayerChosen() const
{
  return m_transport->HasVideoLayer() && m_abilities.videoToKodi;
}

KODI::WINDOWING::PageSource CWebBackendProcess::GetPageSource() const
{
  return m_transport->GetPageSource();
}

std::string CWebBackendProcess::GetEngineProduct() const
{
  std::unique_lock lock(m_critSection);
  return m_abilities.product;
}

void CWebBackendProcess::PrepareEngine(CEvent* cancel)
{
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_WEB_PRELOAD))
    return;

  std::unique_lock lock(m_critSection);
  StartEngine();
  if (cancel)
    AwaitSettledEngine(lock, *cancel);
}

void CWebBackendProcess::AwaitEngine(CEvent& cancel)
{
  std::unique_lock lock(m_critSection);
  StartEngine();
  AwaitSettledEngine(lock, cancel);
}

// with m_critSection held
bool CWebBackendProcess::EngineInTransition() const
{
  return m_engine == EngineState::STARTING || m_engine == EngineState::ENDING;
}

// with m_critSection held
void CWebBackendProcess::SetEngineState(EngineState state)
{
  m_engine = state;
  if (EngineInTransition())
    m_engineSettled.Reset();
  else
    m_engineSettled.Set();
}

// with m_critSection held by lock, which the wait releases
void CWebBackendProcess::AwaitSettledEngine(std::unique_lock<CCriticalSection>& lock,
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

void CWebBackendProcess::StartEngine()
{
  if (!m_started || m_hostEnded)
    return;
  if (m_engine == EngineState::ENDING)
    m_startAfterEnd = true;
  if (m_engine != EngineState::STOPPED)
    return;

  const auto engine = m_engineLookup();
  if (!engine || engine->path.empty())
    return;

  std::map<std::string, std::string> env;
  // the client reads the CDM once, when it starts
  if (!m_cdmDirectory.empty())
    env.emplace("KODI_WEB_CDM_DIR", m_cdmDirectory);
  m_engineCdm = WidevineCdmIn(m_cdmDirectory);
  m_transport->UpdateVideoLayer(m_videoLayerView, env);

  SetEngineState(EngineState::STARTING);
  ++m_engineRun;
  m_abilitiesReported = false;
  m_engineAddon = engine->addonId;
  m_engineVersion = engine->version;
  m_channelConnection = m_transport->StartEngine(engine->path, std::move(env), m_engineRun);
  if (!m_channelConnection)
  {
    PostTask([this] { ReportViewsEnded(EndEngine()); });
  }
}

void CWebBackendProcess::SetCdmDirectory(const std::string& directory)
{
  std::unique_lock lock(m_critSection);
  m_cdmDirectory = directory;
  if (WidevineCdmIn(directory) != m_engineCdm)
    EndEngineAndWait(lock, "another Widevine CDM");
}

void CWebBackendProcess::StopEngine()
{
  std::unique_lock lock(m_critSection);
  EndEngineAndWait(lock, "other settings");
}

// with m_critSection held; a later run means the one ended is over, as an engine starts only once
// the last one stopped, and another thread may start one before this one wakes
void CWebBackendProcess::EndEngineAndWait(std::unique_lock<CCriticalSection>& lock,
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
void CWebBackendProcess::ReportEngineStale()
{
  if (m_engine == EngineState::STARTING)
  {
    m_staleRun = m_engineRun;
    return;
  }
  PostTask([this] { m_observer->OnEngineStale(); });
}

// The engine learns about Kodi's video layer only when it starts, see StartEngine().
void CWebBackendProcess::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting->GetId() == CSettings::SETTING_WEB_ENGINE)
  {
    std::unique_lock lock(m_critSection);
    if (m_started && m_engine != EngineState::STOPPED && m_engine != EngineState::ENDING)
      ReportEngineStale();
    return;
  }

  std::unique_lock lock(m_critSection);
  const bool wanted = m_transport->VideoLayerWanted();
  if (!m_started || m_engine == EngineState::STOPPED || m_engine == EngineState::ENDING ||
      wanted == m_transport->HasVideoLayer())
    return;

  ReportEngineStale();
}

void CWebBackendProcess::SetViewVideoLayer(WebViewId view, bool granted)
{
  {
    std::unique_lock lock(m_critSection);
    if (!m_transport->HasVideoLayer())
      return;

    if (granted)
    {
      if (m_videoLayerView == view || !m_views.contains(view))
        return;
      m_videoLayerView = view;
      m_transport->SetVideoLayerView(view, true);
    }
    else
    {
      if (m_videoLayerView != view)
        return;
      m_videoLayerView = INVALID_WEB_VIEW;
      m_transport->SetVideoLayerView(view, false);
    }
  }
  m_observer->OnViewVideoLayer(view, granted);
}

WebViewId CWebBackendProcess::VideoLayerView() const
{
  return m_videoLayerView;
}

void CWebBackendProcess::OnVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format)
{
  const WebViewId view = VideoLayerView();
  if (view == INVALID_WEB_VIEW)
  {
    frame->Release();
    return;
  }
  m_observer->OnViewVideoFrame(view, frame, format);
}

void CWebBackendProcess::OnVideoRect(const CRect& rect)
{
  const WebViewId view = VideoLayerView();
  if (view != INVALID_WEB_VIEW)
    m_observer->OnViewVideoRect(view, rect);
}

void CWebBackendProcess::OnVideoClear()
{
  const WebViewId view = VideoLayerView();
  if (view != INVALID_WEB_VIEW)
    m_observer->OnViewVideoClear(view);
}

void CWebBackendProcess::OpenView(WebViewId view, const WebViewSetup& setup)
{
  std::unique_lock lock(m_critSection);
  if (m_hostEnded)
  {
    PostTask([this, view] { m_observer->OnViewUnavailable(view, "the web host has stopped"); });
    return;
  }
  const auto engine = m_engine == EngineState::STOPPED ? m_engineLookup() : std::nullopt;
  if (m_engine == EngineState::STOPPED && (!engine || engine->path.empty()))
  {
    PostTask([this, view]
             { m_observer->OnViewUnavailable(view, "no web engine add-on is active"); });
    return;
  }
  if (m_views.empty() && m_engine != EngineState::STOPPED && m_engine != EngineState::ENDING &&
      m_transport->EngineFilesReplaced())
  {
    CLog::LogF(LOGINFO, "ending the web engine because its files were replaced");
    BeginEngineEnd();
  }
  m_views[view] = false;
  if (m_engine == EngineState::ENDING)
  {
    m_nextViews[view] = setup;
    m_startAfterEnd = true;
    return;
  }
  m_filters.AddView(view, setup);
  if (setup.viewportWidth > 0 && setup.viewportHeight > 0)
    m_viewports[view] =
        CSize(static_cast<float>(setup.viewportWidth), static_cast<float>(setup.viewportHeight));
  StartEngine();
  m_channel.OpenView(view, setup);
}

void CWebBackendProcess::CloseView(WebViewId view)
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

void CWebBackendProcess::SetViewVisible(WebViewId view,
                                        std::shared_ptr<WINDOWING::IPageLayer> layer)
{
  const bool visible = layer != nullptr;
  const bool scanout = visible && layer->GetAllocation().scanout;
  std::shared_ptr<WINDOWING::IPageLayer> hidden;
  std::weak_ptr<IWebEngineTransport> transport;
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
      m_transport->SetFocus(TakesKeys(m_shownView) ? m_shownView : INVALID_WEB_VIEW);
      if (visible)
      {
        m_transport->SetScanout(scanout);
        m_transport->ShowCurrentBuffer(view);
      }
      transport = m_transport;
    }
    m_channel.SetViewVisible(view, visible);
  }

  if (visible)
    layer->SetFrameCallback(
        [transport]
        {
          if (const auto running = transport.lock())
            running->FrameDone();
        });
}

void CWebBackendProcess::SetViewPointerArea(WebViewId view, const std::optional<CRect>& area)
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
    m_transport->TouchCancel();
}

void CWebBackendProcess::SetViewTakesKeys(WebViewId view, bool takesKeys)
{
  std::unique_lock lock(m_critSection);
  if (!m_views.contains(view))
    return;

  const auto told = m_takesKeys.find(view);
  if (told != m_takesKeys.end() && told->second == takesKeys)
    return;

  CLog::LogF(LOGDEBUG, "view {} {} the keys", view, takesKeys ? "takes" : "leaves to Kodi");
  m_takesKeys[view] = takesKeys;
  if (m_started && view == m_shownView)
    m_transport->SetFocus(takesKeys ? m_shownView : INVALID_WEB_VIEW);
}

// The engine lays a page out at its surface's size, so the page shows evenly scaled and keeps its
// viewport.
void CWebBackendProcess::SetViewPageRect(WebViewId view, const CRect& screenPixels)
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
    SizeSurfaces();
}

bool CWebBackendProcess::GetViewSize(WebViewId view, float& width, float& height) const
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
CSize CWebBackendProcess::SurfaceSize(WebViewId view) const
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
CSize CWebBackendProcess::ViewSize(WebViewId view) const
{
  const CSize size = SurfaceSize(view);
  return size.IsZero() ? CSize(m_width, m_height) : size;
}

void CWebBackendProcess::SizeSurfaces()
{
  for (const auto& [view, created] : m_views)
  {
    const CSize size = SurfaceSize(view);
    m_transport->SetViewSize(view, static_cast<int32_t>(size.Width()),
                             static_cast<int32_t>(size.Height()));
  }
}

void CWebBackendProcess::OnResetDisplay()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO resolution = gfx.GetResInfo();
  const int32_t refresh = static_cast<int32_t>(std::lround(gfx.GetFPS() * 1000.0f));
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return;

  m_width = static_cast<float>(resolution.iScreenWidth);
  m_height = static_cast<float>(resolution.iScreenHeight);
  m_transport->SetOutputMode(resolution.iScreenWidth, resolution.iScreenHeight, refresh);
  SizeSurfaces();

  // the plane roles, chosen again before a display reset, decide whether a video plane is offered
  if (m_engine == EngineState::STOPPED || !m_transport->VideoPlaneOfferChanged())
    return;

  PostTask([this] { m_observer->OnEngineStale(); });
}

void CWebBackendProcess::LoadUrl(WebViewId view, const std::string& url)
{
  m_channel.LoadUrl(view, url);
}

void CWebBackendProcess::Navigate(WebViewId view, WebNavigation navigation)
{
  m_channel.Navigate(view, navigation);
}

void CWebBackendProcess::RunScript(WebViewId view, const std::string& script)
{
  m_channel.RunScript(view, script);
}

void CWebBackendProcess::SendKey(WebViewId view, WebRemoteKey key, bool down)
{
  if (KeyView() != view)
    return;

  std::unique_lock lock(m_critSection);
  if (m_started)
  {
    const WebKey remoteKey = WebKeyFor(key);
    m_transport->SendKey({remoteKey.keysym.sym, remoteKey.keysym.unicode, remoteKey.keysym.mod,
                          std::string(WebRemoteKeyDomCode(key)), RemoteNativeScancode(key)},
                         down);
  }
}

void CWebBackendProcess::EnterText(WebViewId view, const std::string& text)
{
  if (KeyView() != view)
    return;

  std::unique_lock lock(m_critSection);
  if (m_started)
    m_transport->CommitText(text);
}

void CWebBackendProcess::KeepTextFieldAbove(WebViewId view, float coveredTop)
{
  std::unique_lock lock(m_textSection);
  m_coveredView = coveredTop < 1.0f ? view : INVALID_WEB_VIEW;
  m_coveredTop = coveredTop;
  m_scrolledCaretY.reset();
  lock.unlock();
  KeepCaretAbove();
}

void CWebBackendProcess::OnTextInputState(const std::optional<WebTextInputState>& state)
{
  std::unique_lock lock(m_textSection);
  m_textInput = state;
  lock.unlock();
  if (state)
    KeepCaretAbove();
}

// One caret height of the page stays visible above the keys; a page that cannot scroll reports
// the same caret again, so each position is scrolled for once.
void CWebBackendProcess::KeepCaretAbove()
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
    m_transport->ScrollCaret(x, y, caretBottom - limit);
}

void CWebBackendProcess::AnswerPageRequest(WebViewId view,
                                           WebRequestId request,
                                           const std::string& answer)
{
  m_channel.AnswerPageRequest(view, request, answer);
}

void CWebBackendProcess::AnswerDocumentRequest(WebViewId view,
                                               WebRequestId request,
                                               const std::optional<WebDocument>& document)
{
  m_channel.AnswerDocumentRequest(view, request, document);
}

void CWebBackendProcess::AnswerResourceRequest(WebViewId view,
                                               WebRequestId request,
                                               const std::optional<WebResource>& resource)
{
  m_channel.AnswerResourceRequest(view, request, resource);
}

void CWebBackendProcess::ClearStorage(const std::string& profile)
{
  std::unique_lock lock(m_critSection);
  // The client keeps the profile's data, so it is started for the clear.
  StartEngine();
  if (m_clears.insert(profile).second && m_engine == EngineState::READY)
    m_channel.ClearStorage(profile);
}

// a READY engine has every kept clear already, a starting one gets them when it is ready
void CWebBackendProcess::ResumeStorageClears()
{
  std::unique_lock lock(m_critSection);
  if (!m_clears.empty())
    StartEngine();
}

void CWebBackendProcess::SetContentFilterList(const std::string& name, const std::string& file)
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

void CWebBackendProcess::SendContentFilterList(const std::string& name, const std::string& file)
{
  if (!EngineAppliesContentRules())
  {
    PrepareContentFilterList(name, file);
    return;
  }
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

bool CWebBackendProcess::EngineAppliesContentRules() const
{
  std::unique_lock lock(m_critSection);
  return m_abilities.contentRules;
}

void CWebBackendProcess::PrepareContentFilterList(const std::string& name, const std::string& file)
{
  std::vector<WebViewId> created;
  const bool prepared = m_filters.SetList(name, file, created);
  PostTask(
      [this, name, prepared, file, created]
      {
        if (!file.empty())
          m_observer->OnContentFilterListPrepared(name, prepared);
        std::vector<WebViewId> views;
        {
          std::unique_lock lock(m_critSection);
          for (const WebViewId view : created)
          {
            if (const auto it = m_views.find(view); it != m_views.end() && it->second)
              views.push_back(view);
          }
        }
        for (const WebViewId view : views)
          m_observer->OnViewCreated(view);
      });
}

void CWebBackendProcess::OnEngineAbilities(const WebEngineAbilities& abilities)
{
  std::string addon;
  std::string version;
  {
    std::unique_lock lock(m_critSection);
    m_abilities = abilities;
    m_abilitiesReported = true;
    addon = m_engineAddon;
    version = m_engineVersion;
  }
  SaveEngineAbilities(ENGINE_REPORT, addon, version, abilities);
  m_observer->OnEngineAbilities(abilities);
}

void CWebBackendProcess::OnViewCreated(WebViewId view)
{
  unsigned int run;
  {
    std::unique_lock lock(m_critSection);
    run = m_engineRun;
  }
  OnViewCreated(view, run);
}

void CWebBackendProcess::OnViewCreated(WebViewId view, unsigned int run)
{
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_views.find(view);
    if (run != m_engineRun || it == m_views.end() || it->second)
      return;
    if (!m_boundViews.contains(view))
    {
      m_createdViews.insert(view);
      return;
    }
    if (!MarkViewCreated(view))
      return;
  }
  if (!EngineAppliesContentRules() && !m_filters.Created(view))
  {
    // PrepareContentFilterList() reports the view once its lists are set
    return;
  }
  m_observer->OnViewCreated(view);
}

bool CWebBackendProcess::MarkViewCreated(WebViewId view)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !m_boundViews.contains(view))
    return false;

  it->second = true;
  m_createdViews.erase(view);
  return true;
}

void CWebBackendProcess::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  ForgetView(view);
  m_observer->OnViewUnavailable(view, reason);
}

void CWebBackendProcess::OnViewClosed(WebViewId view)
{
  m_transport->CloseVideoView(view);
  ForgetView(view);
  m_observer->OnViewClosed(view);
}

void CWebBackendProcess::OnViewVideo(WebViewId view, const std::string& videoId)
{
  m_transport->SetViewVideo(view, videoId);
}

void CWebBackendProcess::OnViewExit(WebViewId view)
{
  m_observer->OnViewExit(view);
}

void CWebBackendProcess::ForgetView(WebViewId view)
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  std::unique_lock lock(m_critSection);
  m_views.erase(view);
  m_createdViews.erase(view);
  m_boundViews.erase(view);
  m_viewports.erase(view);
  m_viewSizes.erase(view);
  m_pointerAreas.erase(view);
  m_takesKeys.erase(view);
  m_filters.RemoveView(view);
  if (m_shownView != view)
    return;

  layer = SetShownView(INVALID_WEB_VIEW);
  if (m_started)
    m_transport->SetFocus(INVALID_WEB_VIEW);
}

// with m_critSection held; the caller lets go of the layer returned once it released the section
std::shared_ptr<KODI::WINDOWING::IPageLayer> CWebBackendProcess::SetShownView(
    WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer)
{
  m_shownView = view;
  return std::exchange(m_pageLayer, std::move(layer));
}

// with m_critSection held
bool CWebBackendProcess::TakesKeys(WebViewId view) const
{
  const auto takes = m_takesKeys.find(view);
  return takes == m_takesKeys.end() || takes->second;
}

void CWebBackendProcess::OnViewNewDocument(WebViewId view, const std::string& url)
{
  m_observer->OnViewNewDocument(view, url);
}

void CWebBackendProcess::OnViewUrl(WebViewId view, const std::string& url)
{
  m_observer->OnViewUrl(view, url);
}

void CWebBackendProcess::OnViewTitle(WebViewId view, const std::string& title)
{
  m_observer->OnViewTitle(view, title);
}

void CWebBackendProcess::OnViewHistory(WebViewId view, bool canGoBack, bool canGoForward)
{
  m_observer->OnViewHistory(view, canGoBack, canGoForward);
}

void CWebBackendProcess::OnViewPageRequest(WebViewId view,
                                           WebRequestId request,
                                           const std::string& body)
{
  m_observer->OnViewPageRequest(view, request, body);
}

void CWebBackendProcess::OnViewDocumentRequest(WebViewId view,
                                               WebRequestId request,
                                               const WebDocumentRequest& document)
{
  m_observer->OnViewDocumentRequest(view, request, document);
}

void CWebBackendProcess::OnViewResourceRequest(WebViewId view,
                                               WebRequestId request,
                                               const std::string& url)
{
  m_observer->OnViewResourceRequest(view, request, url);
}

WebKeyTarget CWebBackendProcess::OnViewKey(WebViewId view,
                                           const WebKey& key,
                                           bool down,
                                           bool repeat)
{
  return m_observer->OnViewKey(view, key, down, repeat);
}

void CWebBackendProcess::OnViewKeyHeld(WebViewId view)
{
  m_observer->OnViewKeyHeld(view);
}

void CWebBackendProcess::OnViewInput(WebViewId view)
{
  m_observer->OnViewInput(view);
}

void CWebBackendProcess::OnViewMediaState(WebViewId view, const WebMediaState& state)
{
  m_observer->OnViewMediaState(view, state);
}

void CWebBackendProcess::OnStorageCleared(const std::string& profile)
{
  {
    std::unique_lock lock(m_critSection);
    m_clears.erase(profile);
  }
  m_observer->OnStorageCleared(profile);
}

void CWebBackendProcess::OnContentFilterListPrepared(const std::string& name, bool prepared)
{
  m_observer->OnContentFilterListPrepared(name, prepared);
}

void CWebBackendProcess::OnContentFilterListCompiling(const std::string& name,
                                                      uint64_t done,
                                                      uint64_t total)
{
  m_observer->OnContentFilterListCompiling(name, done, total);
}

bool CWebBackendProcess::OnViewContentCheck(WebViewId view,
                                            const ContentLoad& load,
                                            std::string& hiddenStyle)
{
  if (m_filters.Blocks(view, load))
    return true;
  if (load.types == RESOURCE_TOP_DOCUMENT || load.types == RESOURCE_CHILD_DOCUMENT)
    hiddenStyle = m_filters.HiddenStyle(view, load);
  return false;
}

void CWebBackendProcess::OnViewVideoFrame(WebViewId view,
                                          CVideoBuffer* frame,
                                          const WebVideoFormat& format)
{
  frame->Release();
}

bool CWebBackendProcess::OnKeyboardEvent(const XBMC_keysym& keysym, const CKey& key, bool pressed)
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
    {
      if (kept)
      {
        const auto remoteKey = WebRemoteKeyFor(kept->sym);
        m_transport->SendKey(
            {kept->sym, kept->unicode, kept->mod,
             remoteKey ? std::string(WebRemoteKeyDomCode(*remoteKey)) : std::string{},
             kept->scancode},
            true);
      }
      const auto remoteKey = WebRemoteKeyFor(keysym.sym);
      m_transport->SendKey(
          {keysym.sym, keysym.unicode, keysym.mod,
           remoteKey ? std::string(WebRemoteKeyDomCode(*remoteKey)) : std::string{},
           keysym.scancode},
          pressed);
      return true;
    }
    case WebKeyTarget::KODI:
      if (kept)
        PassKeyToKodi(*kept);
      return false;
  }
  return false;
}

WebViewId CWebBackendProcess::KeyView() const
{
  std::unique_lock lock(m_critSection);
  if (m_engine != EngineState::READY)
    return INVALID_WEB_VIEW;

  const auto view = m_views.find(m_shownView);
  return view != m_views.end() && view->second && m_mappedViews.contains(m_shownView)
             ? m_shownView
             : INVALID_WEB_VIEW;
}

void CWebBackendProcess::PassKeyToKodi(const XBMC_keysym& keysym)
{
  XBMC_Event event{};
  event.type = XBMC_KEYDOWN;
  event.key.keysym = keysym;
  m_passingToKodi = true;
  CServiceBroker::GetInputManager().OnEvent(event);
  m_passingToKodi = false;
}

CWebBackendProcess::PointerTarget CWebBackendProcess::PointerAt(float x, float y) const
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

bool CWebBackendProcess::OnPosition(int x, int y)
{
  const PointerTarget target = PointerAt(static_cast<float>(x), static_cast<float>(y));
  if (!target.point.inside || target.view != m_pointerView)
    LeavePage();
  if (!target.point.inside || DisplayAsleep())
    return false;

  m_pointerView = target.view;
  std::unique_lock lock(m_critSection);
  if (m_started)
    m_transport->PointerMotion(static_cast<int32_t>(std::lround(target.point.point.x)),
                               static_cast<int32_t>(std::lround(target.point.point.y)));
  // Kodi draws the pointer, so the motion goes on to it.
  return false;
}

bool CWebBackendProcess::OnButtonPress(MOUSE::BUTTON_ID button)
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
      m_transport->PointerWheel(-WHEEL_STEP_VALUE120);
      return true;
    case MOUSE::BUTTON_ID::WHEEL_DOWN:
      m_transport->PointerWheel(WHEEL_STEP_VALUE120);
      return true;
    default:
      break;
  }

  if (button != MOUSE::BUTTON_ID::LEFT && button != MOUSE::BUTTON_ID::RIGHT &&
      button != MOUSE::BUTTON_ID::MIDDLE && button != MOUSE::BUTTON_ID::BUTTON4 &&
      button != MOUSE::BUTTON_ID::BUTTON5)
    return false;
  m_pressedButtons.insert(button);
  if (const auto pointerButton = PointerButtonOf(button))
    m_transport->PointerButton(*pointerButton, true);
  return true;
}

void CWebBackendProcess::OnButtonRelease(MOUSE::BUTTON_ID button)
{
  if (m_pressedButtons.erase(button) == 0)
    return;

  std::unique_lock lock(m_critSection);
  if (m_started)
    if (const auto pointerButton = PointerButtonOf(button))
      m_transport->PointerButton(*pointerButton, false);
}

void CWebBackendProcess::LeavePage()
{
  if (std::exchange(m_pointerView, INVALID_WEB_VIEW) == INVALID_WEB_VIEW)
    return;

  const std::set<MOUSE::BUTTON_ID> pressed = std::exchange(m_pressedButtons, {});
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return;
  for (const MOUSE::BUTTON_ID button : pressed)
    if (const auto pointerButton = PointerButtonOf(button))
      m_transport->PointerButton(*pointerButton, false);
  m_transport->PointerLeave();
}

bool CWebBackendProcess::OnTouchEvent(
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
      m_transport->TouchPoint({pointer, surfaceX, surfaceY}, WebTouchAction::DOWN);
      break;
    case TouchInputMove:
      m_transport->TouchPoint({pointer, surfaceX, surfaceY}, WebTouchAction::MOTION);
      break;
    case TouchInputUp:
      m_transport->TouchPoint({pointer, surfaceX, surfaceY}, WebTouchAction::UP);
      break;
    default:
      m_transport->TouchCancel();
      return true;
  }
  m_transport->TouchFrame();
  return true;
}

void CWebBackendProcess::Send(const WebChannelMessage& message)
{
  std::unique_lock lock(m_critSection);
  if (m_engine == EngineState::READY)
    m_channelConnection->Send(message);
  else if (m_engine == EngineState::STARTING)
  {
    PendingMessage pending{message.envelope, {}};
    for (const std::string_view body : message.bodies)
      pending.bodies.emplace_back(body);
    m_pending.push_back(std::move(pending));
  }
}

void CWebBackendProcess::OnViewMapped(WebViewId view, bool mapped)
{
  std::unique_lock lock(m_critSection);
  if (mapped)
    m_mappedViews.insert(view);
  else
    m_mappedViews.erase(view);
}

void CWebBackendProcess::OnViewBuffer(WebViewId view, WINDOWING::PageBuffer buffer)
{
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  {
    std::unique_lock lock(m_critSection);
    if (view == m_shownView)
      layer = m_pageLayer;
  }
  if (layer)
    layer->SetBuffer(std::move(buffer));
  else if (buffer.release)
    buffer.release();
}

void CWebBackendProcess::FrameMove()
{
  m_displayAsleep = DisplayAsleep();
  const WebViewId touched = m_touchActivity.exchange(INVALID_WEB_VIEW);
  if (touched != INVALID_WEB_VIEW)
    m_observer->OnViewInput(touched);
}

void CWebBackendProcess::OnEngineProgramExited(unsigned int run, int status)
{
  CLog::LogF(LOGINFO, "the web engine ended with status {}", status);
  PostTask(
      [this, run]
      {
        {
          std::unique_lock lock(m_critSection);
          if (run != m_engineRun || m_engine == EngineState::STOPPED)
            return;
        }
        ReportViewsEnded(EndEngine());
      });
}

// without its connection the engine does nothing for Kodi, which would wait for it all the same
void CWebBackendProcess::OnClientConnectionEnded()
{
  std::unique_lock lock(m_critSection);
  if (m_started)
    BeginEngineEnd();
}

void CWebBackendProcess::OnTransportEnded()
{
  CLog::LogF(LOGERROR, "the web host has stopped, so web views are unavailable");
  {
    std::unique_lock lock(m_critSection);
    m_hostEnded = true;
  }
  std::unique_lock lock(m_critSection);
  if (m_started)
    BeginEngineEnd();
}

std::map<WebViewId, bool> CWebBackendProcess::EndEngine()
{
  m_transport->EndVideoEngine();
  std::shared_ptr<WINDOWING::IPageLayer> layer;
  std::unique_lock lock(m_critSection);
  auto connection = std::move(m_channelConnection);
  // the next engine starts with the settings as they are then
  m_staleRun.reset();
  m_pending.clear();
  m_viewports.clear();
  m_viewSizes.clear();
  layer = SetShownView(INVALID_WEB_VIEW);
  m_createdViews.clear();
  m_boundViews.clear();
  std::map<WebViewId, bool> ended = std::exchange(m_views, {});
  const std::map<WebViewId, WebViewSetup> next = std::exchange(m_nextViews, {});
  for (const auto& [view, setup] : next)
    ended.erase(view);
  const bool restart = std::exchange(m_startAfterEnd, false);
  m_filters.RemoveViews();
  SetEngineState(EngineState::STOPPED);
  m_engineChanged.notifyAll();
  lock.unlock();
  if (connection)
    connection->Close();
  lock.lock();
  if (restart)
    StartEngine();
  for (const auto& [view, setup] : next)
    OpenView(view, setup);
  return ended;
}

void CWebBackendProcess::ReportViewsEnded(const std::map<WebViewId, bool>& views)
{
  for (const auto& [view, created] : views)
  {
    if (created)
      m_observer->OnViewClosed(view);
    else
      m_observer->OnViewUnavailable(view, "the web engine ended");
  }
}

void CWebBackendProcess::OnEngineReady()
{
  unsigned int run;
  {
    std::unique_lock lock(m_critSection);
    run = m_engineRun;
  }
  PostTask([this, run]() { SetEngineReady(run); });
}

void CWebBackendProcess::SetEngineReady(unsigned int run)
{
  std::unique_lock lock(m_critSection);
  if (m_engine != EngineState::STARTING || m_engineRun != run)
    return;

  CLog::LogF(LOGINFO, "the web engine is ready");
  const bool reported = std::exchange(m_abilitiesReported, true);
  if (!reported)
    m_abilities = {};
  SetEngineState(EngineState::READY);
  for (PendingMessage& message : m_pending)
  {
    std::vector<std::string_view> bodies;
    for (const std::string& body : message.bodies)
      bodies.emplace_back(body);
    m_channelConnection->Send({message.envelope, std::move(bodies)});
  }
  m_pending.clear();
  for (const std::string& profile : m_clears)
    m_channel.ClearStorage(profile);
  m_engineChanged.notifyAll();
  const std::map<std::string, std::string> lists = m_filterLists;
  const std::string addon = m_engineAddon;
  const std::string version = m_engineVersion;
  const bool stale = std::exchange(m_staleRun, std::nullopt) == run;
  lock.unlock();

  if (!reported)
  {
    CLog::LogF(LOGWARNING, "the web engine did not tell what it can do");
    SaveEngineAbilities(ENGINE_REPORT, addon, version, {});
    m_observer->OnEngineAbilities({});
  }
  if (stale)
    m_observer->OnEngineStale();

  // a view that names a list waits in the engine until it comes
  for (const auto& [name, file] : lists)
    SendContentFilterList(name, file);
}

void CWebBackendProcess::OnViewBound(WebViewId view)
{
  bool created = false;
  bool shown = false;
  unsigned int run;
  {
    std::unique_lock lock(m_critSection);
    run = m_engineRun;
    m_boundViews.insert(view);
    created = m_createdViews.contains(view);
    shown = m_shownView == view;
    SizeSurfaces();
  }
  if (shown)
    m_transport->ShowCurrentBuffer(view);
  if (created)
    PostTask([this, view, run] { OnViewCreated(view, run); });
}

void CWebBackendProcess::OnViewUnbound(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  m_boundViews.erase(view);
  m_mappedViews.erase(view);
}

void CWebBackendProcess::OnEngineChannelMessage(unsigned int run, const WebChannelMessage& message)
{
  std::string envelope = message.envelope;
  std::vector<std::string> bodies;
  for (const std::string_view body : message.bodies)
    bodies.emplace_back(body);
  PostTask(
      [this, envelope = std::move(envelope), bodies = std::move(bodies), run]() mutable
      {
        std::vector<std::string_view> views;
        for (const std::string& body : bodies)
          views.emplace_back(body);
        {
          std::unique_lock lock(m_critSection);
          if (run != m_engineRun || m_engine == EngineState::STOPPED ||
              m_engine == EngineState::ENDING)
            return;
        }
        Receive({std::move(envelope), std::move(views)});
      });
}

void CWebBackendProcess::OnEngineChannelEnded(unsigned int run, bool violation)
{
  PostTask(
      [this, run, violation]
      {
        std::unique_lock lock(m_critSection);
        if (run != m_engineRun || m_engine == EngineState::STOPPED ||
            m_engine == EngineState::ENDING)
          return;
        CLog::LogF(LOGERROR, "ending the web engine: channel {}",
                   violation ? "violation" : "closed");
        BeginEngineEnd();
      });
}

void CWebBackendProcess::Receive(const WebChannelMessage& message)
{
  if (!m_channel.Receive(message, *this))
    Reject("a message breaks the rules of the channel");
}

void CWebBackendProcess::Reject(const std::string& reason)
{
  CLog::LogF(LOGERROR, "ending the web engine: {}", reason);
  std::unique_lock lock(m_critSection);
  if (!m_started)
    return;

  BeginEngineEnd();
}

// with m_critSection held; what was sent for the engine ends with it, what comes until it has
// ended is for the next one
void CWebBackendProcess::BeginEngineEnd()
{
  if (m_engine == EngineState::STOPPED || m_engine == EngineState::ENDING)
    return;

  SetEngineState(EngineState::ENDING);
  m_pending.clear();
  m_transport->TerminateEngine();
}

void CWebBackendProcess::Process()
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

void CWebBackendProcess::PostTask(std::function<void()> task)
{
  std::unique_lock lock(m_taskSection);
  if (m_bStop)
    return;

  m_tasks.push_back(std::move(task));
  m_tasksQueued.notifyAll();
}

std::list<std::function<void()>> CWebBackendProcess::TakeTasks()
{
  std::unique_lock lock(m_taskSection);
  m_tasksQueued.wait(lock, [this] { return m_bStop || !m_tasks.empty(); });
  return std::exchange(m_tasks, {});
}

void CWebBackendProcess::StopTasks()
{
  std::unique_lock lock(m_taskSection);
  m_bStop = true;
  m_tasks.clear();
  m_tasksQueued.notifyAll();
}
