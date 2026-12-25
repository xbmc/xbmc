/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/test/TestGUIStubs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "web/IWebViewOwner.h"
#include "web/WebInputLimits.h"
#include "web/WebKeySystems.h"
#include "web/WebRemoteKeys.h"
#include "web/WebTextFocus.h"
#include "web/WebViewManager.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebBackend.h"
#include "web/test/LogText.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
class CFakeOwner : public IWebViewOwner
{
public:
  void OnViewCreated(WebViewId view) override { m_created.push_back(view); }
  void OnViewClosed(WebViewId view) override { m_closed.push_back(view); }
  void OnViewExit(WebViewId view) override { m_exits.push_back(view); }
  void OnViewNewDocument(WebViewId view, const std::string& url) override
  {
    m_documents.push_back(url);
  }
  std::string OnViewPageRequest(WebViewId view, const std::string& body) override
  {
    ++m_pageRequests;
    return "answer to " + body;
  }
  void OnViewKeySystems(WebViewId view, const std::vector<WebKeySystem>& keySystems) override
  {
    m_keySystems.push_back(keySystems);
  }
  void OnViewMediaState(WebViewId view, const WebMediaState& state) override
  {
    m_mediaStates.emplace_back(view, state);
  }
  std::optional<WebDocument> OnViewDocumentRequest(WebViewId view,
                                                   const WebDocumentRequest& document) override
  {
    ++m_documentRequests;
    WebDocument result;
    result.url = document.url;
    result.body = "<html/>";
    return result;
  }
  std::optional<WebResource> OnViewResourceRequest(WebViewId view, const std::string& url) override
  {
    ++m_resourceRequests;
    if (url != "orb://player")
      return {};
    WebResource result;
    result.mimeType = "text/html";
    return result;
  }
  WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat) override
  {
    return m_keyTarget;
  }
  std::optional<CRect> OnViewPointerArea(WebViewId view) override { return m_area; }
  bool OnViewTakesKeys(WebViewId view) override { return m_takesKeys; }
  CRect OnViewPageRect(WebViewId view) override { return m_pageRect; }
  void OnViewVideoLayer(WebViewId view, bool held) override
  {
    m_videoLayer.emplace_back(view, held);
  }
  void OnViewTextField(WebViewId view, const std::optional<WebTextField>& field) override
  {
    m_textFields.push_back(field);
  }

  WebKeyTarget m_keyTarget{WebKeyTarget::HOLD};
  unsigned int m_pageRequests{0};
  unsigned int m_documentRequests{0};
  unsigned int m_resourceRequests{0};
  std::vector<std::optional<WebTextField>> m_textFields;
  std::vector<std::pair<WebViewId, bool>> m_videoLayer;
  std::optional<CRect> m_area;
  bool m_takesKeys{true};
  CRect m_pageRect;
  std::vector<WebViewId> m_created;
  std::vector<WebViewId> m_closed;
  std::vector<WebViewId> m_exits;
  std::vector<std::string> m_documents;
  std::vector<std::vector<WebKeySystem>> m_keySystems;
  std::vector<std::pair<WebViewId, WebMediaState>> m_mediaStates;
};

class CTestFrame : public CVideoBuffer
{
public:
  explicit CTestFrame(int id) : CVideoBuffer(id) {}
};

class CTestFramePool : public IVideoBufferPool
{
public:
  CVideoBuffer* Get() override
  {
    m_frame.Acquire(GetPtr());
    return &m_frame;
  }
  void Return(int id) override { ++m_returned; }

  CTestFrame m_frame{0};
  int m_returned{0};
};

//! The storage clears of the Wayland backend: each is kept until an engine answers it, once, and
//! an engine that ended answers none of them, which the next one that runs answers
class CEngineLogBackend : public CFakeWebBackend
{
public:
  void ClearStorage(const std::string& profile) override
  {
    CFakeWebBackend::ClearStorage(profile);
    m_log.push_back(CLEAR + profile);
    m_kept.insert(profile);
    m_running = true;
  }
  void OpenView(WebViewId view, const WebViewSetup& setup) override
  {
    CFakeWebBackend::OpenView(view, setup);
    m_running = true;
  }
  void ResumeStorageClears() override
  {
    CFakeWebBackend::ResumeStorageClears();
    m_running = m_running || !m_kept.empty();
  }
  void EndEngine()
  {
    m_log.push_back(STOP);
    m_running = false;
  }
  void AnswerClears()
  {
    if (!m_running)
      return;
    for (const std::string& profile : std::exchange(m_kept, {}))
      m_observer->OnStorageCleared(profile);
  }

  static inline const std::string CLEAR{"clear "};
  static inline const std::string STOP{"stop"};
  std::vector<std::string> m_log;
  std::set<std::string> m_kept;
  bool m_running{false};
};

//! Ends the running engine at each hand-over of the CDM, as the Wayland backend ends an engine
//! started without the CDM that is installed
class CCdmEndsEngineBackend : public CEngineLogBackend
{
public:
  void SetCdmDirectory(const std::string& directory) override
  {
    CEngineLogBackend::SetCdmDirectory(directory);
    if (m_running)
      EndEngine();
  }
};

//! Reports the engine stale while it stops, as a task of the backend's thread running then does
class CStaleOnStopBackend : public CFakeWebBackend
{
public:
  void Stop() override { m_observer->OnEngineStale(); }
};

//! Runs a function of the test while it ends the engine, as another thread of Kodi may then
class CActsWhileStoppingBackend : public CFakeWebBackend
{
public:
  void StopEngine() override
  {
    CFakeWebBackend::StopEngine();
    m_whileStopping();
  }

  std::function<void()> m_whileStopping;
};

class TestWebViewManager : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ForgetStorageProfiles();
    auto backend = std::make_unique<CFakeWebBackend>();
    m_backend = backend.get();
    ASSERT_TRUE(m_manager.Start(std::move(backend), m_pageLayers));
  }

  void TearDown() override { ForgetStorageProfiles(); }

  template<typename Backend>
  Backend* Restart()
  {
    m_manager.Stop();
    auto backend = std::make_unique<Backend>();
    Backend* started = backend.get();
    m_backend = started;
    EXPECT_TRUE(m_manager.Start(std::move(backend), m_pageLayers));
    return started;
  }

  std::shared_ptr<CFakePageLayer> Layer(size_t made) const
  {
    return made < m_pageLayers->m_created.size() ? m_pageLayers->m_created[made].lock() : nullptr;
  }

  int m_activity{0};
  std::shared_ptr<CFakePageLayers> m_pageLayers{std::make_shared<CFakePageLayers>()};
  CWebViewManager m_manager{[this]() { ++m_activity; }};
  CFakeWebBackend* m_backend{nullptr};
  std::shared_ptr<CFakeOwner> m_owner{std::make_shared<CFakeOwner>()};
};
} // unnamed namespace

TEST(TestWebViewManagerWithoutBackend, OpensNoView)
{
  CWebViewManager manager;
  EXPECT_FALSE(manager.HasBackend());
  EXPECT_EQ(manager.OpenView(WebViewSetup(), std::make_shared<CFakeOwner>()), INVALID_WEB_VIEW);
  EXPECT_FALSE(manager.CanShowViews());
}

TEST(TestWebViewManagerWithoutBackend, StartsNoBackendThePageLayersCannotShow)
{
  CWebViewManager manager;
  auto backend = std::make_unique<CFakeWebBackend>();
  const std::shared_ptr<int> starts = backend->m_starts;
  auto pageLayers = std::make_shared<CFakePageLayers>();
  pageLayers->m_caps = {{}, {}, false, false};
  EXPECT_FALSE(manager.Start(std::move(backend), pageLayers));
  EXPECT_EQ(*starts, 0);
  EXPECT_FALSE(manager.CanShowViews());
}

TEST(TestWebViewManagerWithoutBackend, StartsNoBackendInAWindowSystemWithoutPageLayers)
{
  KODI::GUILIB::TEST::CTestWinSystem winSystem;
  CWinSystemBase* previous = CServiceBroker::GetWinSystem();
  CServiceBroker::RegisterWinSystem(&winSystem);

  CWebViewManager manager;
  auto backend = std::make_unique<CFakeWebBackend>();
  const std::shared_ptr<int> starts = backend->m_starts;
  EXPECT_FALSE(manager.Start(std::move(backend)));
  EXPECT_EQ(*starts, 0);
  EXPECT_FALSE(manager.CanShowViews());

  if (previous)
    CServiceBroker::RegisterWinSystem(previous);
  else
    CServiceBroker::UnregisterWinSystem();
}

TEST(TestWebViewManagerWithoutBackend, StartsNoBackendWithoutAnEngine)
{
  CWebViewManager manager;
  manager.Start();
  EXPECT_FALSE(manager.HasBackend());
  EXPECT_FALSE(manager.CanShowViews());

  // the setting can name an engine that is not installed, and nothing starts for it
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const std::string was{settings->GetString(CSettings::SETTING_WEB_ENGINE)};
  settings->SetString(CSettings::SETTING_WEB_ENGINE, "webengine.test");
  EXPECT_FALSE(manager.CanShowViews());
  settings->SetString(CSettings::SETTING_WEB_ENGINE, was);
}

TEST(TestWebViewManagerWithoutBackend, KeepsAPrepareEngineAskedWithoutABackend)
{
  CWebViewManager manager;
  CEvent cancel;
  manager.PrepareEngine(nullptr);
  manager.PrepareEngine(&cancel);

  auto backend = std::make_unique<CFakeWebBackend>();
  const std::shared_ptr<int> prepared = backend->m_enginesPrepared;
  const std::shared_ptr<bool> atOnce = backend->m_preparedAtOnce;
  ASSERT_TRUE(manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));
  EXPECT_EQ(*prepared, 1);
  EXPECT_TRUE(*atOnce);
}

TEST(TestWebViewManagerWithoutBackend, ForgetsAPrepareEngineAskedBeforeAStop)
{
  CWebViewManager manager;
  manager.PrepareEngine(nullptr);
  manager.Stop();

  auto backend = std::make_unique<CFakeWebBackend>();
  const std::shared_ptr<int> prepared = backend->m_enginesPrepared;
  ASSERT_TRUE(manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));
  EXPECT_EQ(*prepared, 0);
}

TEST(TestWebViewManagerWithoutBackend, PassesAPrepareEngineAskedWithABackendToTheBackend)
{
  CWebViewManager manager;
  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  ASSERT_TRUE(manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));

  CEvent cancel;
  manager.PrepareEngine(&cancel);
  EXPECT_EQ(*fake->m_enginesPrepared, 1);
  EXPECT_FALSE(*fake->m_preparedAtOnce);
}

TEST_F(TestWebViewManager, OpensViewsWithTheirSetup)
{
  WebViewSetup setup;
  setup.storageProfile = "hbbtv.17";
  setup.pageRequestPrompt = "__orb_bridge__";

  const WebViewId first = m_manager.OpenView(setup, m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);

  EXPECT_NE(first, INVALID_WEB_VIEW);
  EXPECT_NE(second, INVALID_WEB_VIEW);
  EXPECT_NE(first, second);
  ASSERT_EQ(m_backend->m_opened.count(first), 1U);
  EXPECT_EQ(m_backend->m_opened[first].storageProfile, "hbbtv.17");
  EXPECT_EQ(m_backend->m_opened[first].pageRequestPrompt, "__orb_bridge__");
  EXPECT_TRUE(m_manager.CanShowViews());
  EXPECT_EQ(m_manager.GetEngineProduct(), "FakeWebKit/1.0");
}

TEST_F(TestWebViewManager, OpensNoViewWhoseBackendHandsOverNothingTheWindowSystemTakes)
{
  m_backend->m_pageSource = {KODI::WINDOWING::NativeViewKind::ANDROID_VIEW, {}};
  EXPECT_FALSE(m_manager.CanShowViews());
  EXPECT_EQ(m_manager.OpenView(WebViewSetup(), m_owner), INVALID_WEB_VIEW);
  EXPECT_TRUE(m_backend->m_opened.empty());

  m_pageLayers->m_caps.nativeViews = {KODI::WINDOWING::NativeViewKind::ANDROID_VIEW};
  EXPECT_TRUE(m_manager.CanShowViews());
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_TRUE(m_backend->m_opened.contains(view));

  // a window system that has no layer now shows the page once it has one
  m_pageLayers->m_creates = false;
  m_manager.SetViewVisible(view, true);
  EXPECT_FALSE(m_backend->m_visible[view]);
  m_pageLayers->m_creates = true;
  m_manager.SetViewVisible(view, true);
  EXPECT_TRUE(m_backend->m_visible[view]);
}

TEST_F(TestWebViewManager, GivesTheShownViewAPageLayer)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_TRUE(m_pageLayers->m_created.empty());

  m_manager.SetViewVisible(view, true);
  const std::shared_ptr<CFakePageLayer> layer = Layer(0);
  ASSERT_NE(layer, nullptr);
  EXPECT_EQ(m_backend->m_layers[view], layer);
  EXPECT_TRUE(layer->m_visible);

  m_manager.SetViewVisible(view, true);
  EXPECT_EQ(m_pageLayers->m_created.size(), 1U);
  EXPECT_EQ(m_backend->m_layers[view], layer);
}

TEST_F(TestWebViewManager, TakesThePageLayerBackWhenTheViewHides)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetViewVisible(view, true);
  std::shared_ptr<CFakePageLayer> layer = Layer(0);
  ASSERT_NE(layer, nullptr);

  m_manager.SetViewVisible(view, false);
  EXPECT_EQ(m_backend->m_layers[view], nullptr);
  EXPECT_FALSE(layer->m_visible);
  layer.reset();
  EXPECT_TRUE(m_pageLayers->m_created[0].expired());

  m_manager.SetViewVisible(view, true);
  layer = Layer(1);
  ASSERT_NE(layer, nullptr);
  m_manager.CloseView(view);
  EXPECT_FALSE(layer->m_visible);
  EXPECT_EQ(m_manager.GetShownView(), INVALID_WEB_VIEW);
}

// One view at a time is shown, each in a layer of its own
TEST_F(TestWebViewManager, GivesTheNextShownViewALayerOfItsOwn)
{
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetViewVisible(first, true);
  const std::shared_ptr<CFakePageLayer> firstLayer = Layer(0);
  ASSERT_NE(firstLayer, nullptr);

  m_manager.SetViewVisible(second, true);
  const std::shared_ptr<CFakePageLayer> secondLayer = Layer(1);
  ASSERT_NE(secondLayer, nullptr);
  EXPECT_EQ(m_backend->m_layers[first], nullptr);
  EXPECT_FALSE(firstLayer->m_visible);
  EXPECT_EQ(m_backend->m_layers[second], secondLayer);
  EXPECT_TRUE(secondLayer->m_visible);
  EXPECT_EQ(m_manager.GetShownView(), second);

  m_manager.SetViewVisible(first, false);
  EXPECT_EQ(m_backend->m_layers[second], secondLayer);
  EXPECT_TRUE(secondLayer->m_visible);
}

TEST_F(TestWebViewManager, ShowsTheShownViewInANewLayerOnceTheLayersAreLost)
{
  m_manager.OnPageLayersLost();
  EXPECT_TRUE(m_pageLayers->m_created.empty());

  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetViewVisible(view, true);
  const std::shared_ptr<CFakePageLayer> lost = Layer(0);
  ASSERT_NE(lost, nullptr);

  m_manager.OnPageLayersLost();
  const std::shared_ptr<CFakePageLayer> layer = Layer(1);
  ASSERT_NE(layer, nullptr);
  EXPECT_FALSE(lost->m_visible);
  EXPECT_TRUE(layer->m_visible);
  EXPECT_EQ(m_backend->m_layers[view], layer);
  EXPECT_EQ(m_manager.GetShownView(), view);
}

TEST_F(TestWebViewManager, PlacesThePageLayerWhereTheOwnerSaysThePageIs)
{
  const CRect pillarbox(240.0f, 0.0f, 1680.0f, 1080.0f);
  const CRect screen(0.0f, 0.0f, 1920.0f, 1080.0f);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_owner->m_pageRect = pillarbox;
  m_manager.PlacePageLayer();

  m_manager.SetViewVisible(view, true);
  const std::shared_ptr<CFakePageLayer> layer = Layer(0);
  ASSERT_NE(layer, nullptr);
  m_manager.PlacePageLayer();
  m_manager.PlacePageLayer();
  m_owner->m_pageRect = screen;
  m_manager.PlacePageLayer();
  EXPECT_EQ(layer->m_destinations, (std::vector<CRect>{pillarbox, screen}));
  using Placed = std::vector<std::pair<WebViewId, CRect>>;
  EXPECT_EQ(m_backend->m_pageRects, (Placed{{view, pillarbox}, {view, screen}}));

  m_manager.SetViewVisible(view, false);
  m_manager.SetViewVisible(view, true);
  const std::shared_ptr<CFakePageLayer> next = Layer(1);
  ASSERT_NE(next, nullptr);
  m_manager.PlacePageLayer();
  EXPECT_EQ(next->m_destinations, std::vector<CRect>{screen});
  EXPECT_EQ(layer->m_destinations.size(), 2U);
  EXPECT_EQ(m_backend->m_pageRects.size(), 3U);
}

// The graphics context of a window system without a mode describes a 1280x720 screen.
TEST_F(TestWebViewManager, CoversTheScreenWithAPageItsOwnerDoesNotPlace)
{
  KODI::GUILIB::TEST::CTestWinSystem winSystem;
  CWinSystemBase* previous = CServiceBroker::GetWinSystem();
  CServiceBroker::RegisterWinSystem(&winSystem);

  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetViewVisible(view, true);
  m_manager.PlacePageLayer();
  const std::shared_ptr<CFakePageLayer> layer = Layer(0);

  if (previous)
    CServiceBroker::RegisterWinSystem(previous);
  else
    CServiceBroker::UnregisterWinSystem();
  ASSERT_NE(layer, nullptr);
  EXPECT_EQ(layer->m_destinations, std::vector<CRect>{CRect(0.0f, 0.0f, 1280.0f, 720.0f)});
}

TEST_F(TestWebViewManager, HandsEventsToTheOwner)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewCreated(view);
  m_backend->m_observer->OnViewNewDocument(view, "https://example.org/");

  EXPECT_EQ(m_owner->m_created, std::vector<WebViewId>{view});
  EXPECT_EQ(m_owner->m_documents, std::vector<std::string>{"https://example.org/"});
  EXPECT_EQ(m_backend->m_observer->OnViewKey(view, WebKey(), true, false), WebKeyTarget::HOLD);
}

TEST_F(TestWebViewManager, HandsThePageAskingToLeaveToTheOwner)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewCreated(view);
  m_backend->m_observer->OnViewExit(view);
  m_backend->m_observer->OnViewExit(view + 1);

  EXPECT_EQ(m_owner->m_exits, std::vector<WebViewId>{view});
  EXPECT_TRUE(m_owner->m_closed.empty());
  EXPECT_TRUE(m_backend->m_closed.empty());
}

TEST_F(TestWebViewManager, TellsTheBackendWhereAShownPageTakesThePointer)
{
  const CRect screen(0.0f, 0.0f, 1920.0f, 1080.0f);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_owner->m_area = screen;
  m_manager.UpdatePointerAreas();
  m_manager.SetViewVisible(view, true);
  m_manager.UpdatePointerAreas();

  m_backend->m_observer->OnViewCreated(view);
  m_manager.UpdatePointerAreas();
  m_manager.UpdatePointerAreas();
  m_owner->m_area.reset();
  m_manager.UpdatePointerAreas();
  m_owner->m_area = screen;
  m_manager.UpdatePointerAreas();
  m_manager.SetViewVisible(view, false);
  m_manager.UpdatePointerAreas();
  m_manager.SetViewVisible(view, true);
  m_manager.UpdatePointerAreas();
  m_manager.CloseView(view);
  m_manager.UpdatePointerAreas();

  const std::vector<std::pair<WebViewId, std::optional<CRect>>> told = {
      {view, screen}, {view, {}}, {view, screen}, {view, {}}, {view, screen}, {view, {}}};
  EXPECT_EQ(m_backend->m_pointerAreas, told);
}

TEST_F(TestWebViewManager, TellsTheBackendWhetherAShownPageTakesTheKeys)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewCreated(view);
  m_manager.SetViewVisible(view, true);
  m_owner->m_takesKeys = false;
  m_manager.UpdateTakesKeys();
  EXPECT_EQ(m_backend->m_takesKeys, (std::vector<std::pair<WebViewId, bool>>{{view, false}}));
  m_manager.UpdateTakesKeys();
  m_owner->m_takesKeys = true;
  m_manager.UpdateTakesKeys();
  m_manager.UpdateTakesKeys();

  const auto unshownOwner = std::make_shared<CFakeOwner>();
  unshownOwner->m_takesKeys = false;
  const WebViewId unshown = m_manager.OpenView(WebViewSetup(), unshownOwner);
  m_backend->m_observer->OnViewCreated(unshown);
  m_manager.UpdateTakesKeys();

  const std::vector<std::pair<WebViewId, bool>> told = {{view, false}, {view, true}};
  EXPECT_EQ(m_backend->m_takesKeys, told);
}

TEST_F(TestWebViewManager, DropsTheKeysRecordWhenItsViewCloses)
{
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewCreated(first);
  m_manager.SetViewVisible(first, true);
  m_owner->m_takesKeys = false;
  m_manager.UpdateTakesKeys();
  m_manager.CloseView(first);
  m_manager.UpdateTakesKeys();

  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewCreated(second);
  m_manager.SetViewVisible(second, true);
  m_manager.UpdateTakesKeys();

  const std::vector<std::pair<WebViewId, bool>> told = {{first, false}, {second, false}};
  EXPECT_EQ(m_backend->m_takesKeys, told);
}

TEST_F(TestWebViewManager, SendsKeysToTheBackend)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SendKey(view, WebRemoteKey::RED, true);
  m_manager.SendKey(view, WebRemoteKey::RED, false);

  const std::vector<std::tuple<WebViewId, WebRemoteKey, bool>> keys = {
      {view, WebRemoteKey::RED, true}, {view, WebRemoteKey::RED, false}};
  EXPECT_EQ(m_backend->m_keys, keys);
}

TEST_F(TestWebViewManager, AsksAnEngineThatPausesMediaToPauseAPage)
{
  m_backend->m_pausesMedia = true;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_TRUE(m_manager.SetViewMediaPaused(view, true));
  EXPECT_TRUE(m_manager.SetViewMediaPaused(view, false));

  const std::vector<std::pair<WebViewId, bool>> requests = {{view, true}, {view, false}};
  EXPECT_EQ(m_backend->m_mediaPauses, requests);
}

TEST_F(TestWebViewManager, TellsThatAnEngineCannotPauseAPage)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_FALSE(m_manager.SetViewMediaPaused(view, true));
  EXPECT_TRUE(m_backend->m_mediaPauses.empty());
}

TEST(TestWebViewManagerWithoutBackend, PausesNoPage)
{
  CWebViewManager manager;
  EXPECT_FALSE(manager.SetViewMediaPaused(1, true));
}

TEST_F(TestWebViewManager, NavigatesTheHistoryOfAView)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.Navigate(view, WebNavigation::BACK);
  m_manager.Navigate(view, WebNavigation::FORWARD);
  m_manager.Navigate(view, WebNavigation::RELOAD);

  const std::vector<std::pair<WebViewId, WebNavigation>> navigations = {
      {view, WebNavigation::BACK}, {view, WebNavigation::FORWARD}, {view, WebNavigation::RELOAD}};
  EXPECT_EQ(m_backend->m_navigations, navigations);
}

TEST_F(TestWebViewManager, KnowsWhereEachViewIs)
{
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_EQ(m_manager.GetViewNavigation(first), WebNavigationState());

  m_backend->m_observer->OnViewUrl(first, "https://example.org/");
  m_backend->m_observer->OnViewTitle(first, "Example");
  m_backend->m_observer->OnViewHistory(first, true, false);
  m_backend->m_observer->OnViewUrl(second, "https://example.com/#home");
  m_backend->m_observer->OnViewHistory(second, false, true);
  m_backend->m_observer->OnViewUrl(second + 1, "https://example.net/");

  EXPECT_EQ(m_manager.GetViewNavigation(first),
            (WebNavigationState{"https://example.org/", "Example", true, false}));
  EXPECT_EQ(m_manager.GetViewNavigation(second),
            (WebNavigationState{"https://example.com/#home", "", false, true}));
  EXPECT_EQ(m_manager.GetViewNavigation(second + 1), WebNavigationState());

  m_backend->m_observer->OnViewTitle(first, "");
  m_backend->m_observer->OnViewHistory(first, true, true);
  EXPECT_EQ(m_manager.GetViewNavigation(first),
            (WebNavigationState{"https://example.org/", "", true, true}));

  m_manager.CloseView(first);
  m_backend->m_observer->OnViewTitle(first, "Late");
  EXPECT_EQ(m_manager.GetViewNavigation(first), WebNavigationState());
  m_backend->m_observer->OnViewClosed(second);
  EXPECT_EQ(m_manager.GetViewNavigation(second), WebNavigationState());
}

TEST_F(TestWebViewManager, KnowsTheViewShownLast)
{
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_EQ(m_manager.GetShownView(), INVALID_WEB_VIEW);

  m_manager.SetViewVisible(first, true);
  EXPECT_EQ(m_manager.GetShownView(), first);
  m_manager.SetViewVisible(second, true);
  EXPECT_EQ(m_manager.GetShownView(), second);
  m_manager.SetViewVisible(first, false);
  EXPECT_EQ(m_manager.GetShownView(), second);
  m_manager.CloseView(second);
  EXPECT_EQ(m_manager.GetShownView(), INVALID_WEB_VIEW);
}

TEST_F(TestWebViewManager, CountsInputAPageTakesAsActivity)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewInput(view);
  m_backend->m_observer->OnViewKey(view, WebKey(), true, false);
  m_owner->m_keyTarget = WebKeyTarget::KODI;
  m_backend->m_observer->OnViewKey(view, WebKey(), true, false);
  m_backend->m_observer->OnViewInput(view + 1);

  EXPECT_EQ(m_activity, 2);
}

TEST_F(TestWebViewManager, TellsWhatTheShownPagesPlay)
{
  const WebViewId page = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId hidden = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetViewVisible(page, true);
  EXPECT_EQ(m_manager.GetPlayingMedia(), WebMediaState());

  m_backend->m_observer->OnViewMediaState(hidden, {true, true, true});
  m_backend->m_observer->OnViewMediaState(page, {true, true, false});
  EXPECT_EQ(m_manager.GetPlayingMedia(), WebMediaState());

  m_backend->m_observer->OnViewMediaState(page, {false, true, true});
  EXPECT_EQ(m_manager.GetPlayingMedia(), (WebMediaState{false, true, true}));

  m_manager.SetViewVisible(hidden, true);
  EXPECT_EQ(m_manager.GetPlayingMedia(), (WebMediaState{true, true, true}));

  m_manager.CloseView(hidden);
  EXPECT_EQ(m_manager.GetPlayingMedia(), (WebMediaState{false, true, true}));

  m_backend->m_observer->OnViewMediaState(hidden, {true, false, true});
  m_manager.SetViewVisible(page, false);
  EXPECT_EQ(m_manager.GetPlayingMedia(), WebMediaState());
}

TEST_F(TestWebViewManager, TellsTheOwnerWhatItsPagePlays)
{
  using MediaStates = std::vector<std::pair<WebViewId, WebMediaState>>;
  const auto other = std::make_shared<CFakeOwner>();
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId closed = m_manager.OpenView(WebViewSetup(), other);
  const WebViewId ended = m_manager.OpenView(WebViewSetup(), other);

  m_backend->m_observer->OnViewMediaState(view, {true, false, true});
  m_backend->m_observer->OnViewMediaState(view, {true, false, true});
  m_backend->m_observer->OnViewMediaState(view, {true, false, false});
  EXPECT_EQ(m_owner->m_mediaStates,
            (MediaStates{{view, {true, false, true}}, {view, {true, false, false}}}));

  m_backend->m_observer->OnViewMediaState(closed, {false, true, true});
  EXPECT_EQ(other->m_mediaStates, (MediaStates{{closed, {false, true, true}}}));
  EXPECT_EQ(m_owner->m_mediaStates.size(), 2U);

  m_manager.CloseView(closed);
  m_backend->m_observer->OnViewClosed(ended);
  m_backend->m_observer->OnViewMediaState(closed, {true, true, true});
  m_backend->m_observer->OnViewMediaState(ended, {true, true, true});
  m_backend->m_observer->OnViewMediaState(ended + 1, {true, true, true});
  EXPECT_EQ(other->m_mediaStates.size(), 1U);
  EXPECT_EQ(m_owner->m_mediaStates.size(), 2U);
}

TEST_F(TestWebViewManager, AnswersRequestsWithTheOwnersAnswers)
{
  WebViewSetup setup;
  setup.pageRequestPrompt = "__orb_bridge__";
  const WebViewId view = m_manager.OpenView(setup, m_owner);

  m_backend->m_observer->OnViewPageRequest(view, 7, "{}");
  EXPECT_EQ(m_backend->m_pageAnswers[7], "answer to {}");

  WebDocumentRequest document;
  document.url = "https://example.org/app";
  m_backend->m_observer->OnViewDocumentRequest(view, 8, document);
  ASSERT_TRUE(m_backend->m_documentAnswers[8].has_value());
  EXPECT_EQ(m_backend->m_documentAnswers[8]->url, "https://example.org/app");

  m_backend->m_observer->OnViewResourceRequest(view, 9, "orb://player");
  EXPECT_TRUE(m_backend->m_resourceAnswers[9].has_value());
  m_backend->m_observer->OnViewResourceRequest(view, 10, "orb://other");
  ASSERT_EQ(m_backend->m_resourceAnswers.count(10), 1U);
  EXPECT_FALSE(m_backend->m_resourceAnswers[10].has_value());
}

TEST_F(TestWebViewManager, BoundsNavigationAndNewDocumentUrls)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  const CLogText log;
  const std::string url(MAX_URL_BYTES, 'u');
  const std::string title(MAX_TITLE_BYTES, 't');
  m_backend->m_observer->OnViewUrl(view, url);
  m_backend->m_observer->OnViewTitle(view, title);
  m_backend->m_observer->OnViewNewDocument(view, url);
  EXPECT_EQ(m_manager.GetViewNavigation(view).url, url);
  EXPECT_EQ(m_manager.GetViewNavigation(view).title, title);
  ASSERT_EQ(m_owner->m_documents.size(), 1U);
  EXPECT_EQ(m_owner->m_documents.back(), url);

  m_backend->m_observer->OnViewUrl(view, url + "u");
  m_backend->m_observer->OnViewUrl(view, url + "u");
  m_backend->m_observer->OnViewTitle(view, title + "t");
  EXPECT_TRUE(m_manager.GetViewNavigation(view).url.empty());
  EXPECT_EQ(m_manager.GetViewNavigation(view).title, title);
  m_backend->m_observer->OnViewTitle(view, std::string(MAX_TITLE_BYTES - 1, 't') + "\xc3\xa9");
  EXPECT_EQ(m_manager.GetViewNavigation(view).title, std::string(MAX_TITLE_BYTES - 1, 't'));
  m_backend->m_observer->OnViewNewDocument(view, url + "u");
  m_backend->m_observer->OnViewNewDocument(view, url + "u");
  ASSERT_EQ(m_owner->m_documents.size(), 3U);
  EXPECT_EQ(m_owner->m_documents.back(), url + "u");

  const std::string text = log.Text();
  EXPECT_EQ(text.find(url), std::string::npos);
  EXPECT_EQ(text.find(title), std::string::npos);
  const size_t firstUrl = text.find("refusing URL");
  ASSERT_NE(firstUrl, std::string::npos);
  EXPECT_EQ(text.find("refusing URL", firstUrl + 1), std::string::npos);
}

TEST_F(TestWebViewManager, BoundsPageRequestsAndKeepsOversizedTextFocused)
{
  WebViewSetup setup;
  setup.pageRequestPrompt = "__orb_bridge__";
  const WebViewId view = m_manager.OpenView(setup, m_owner);
  const CLogText log;
  const std::string prefix = R"(kodi-text-focus:1{"type":"textarea","text":")";
  const std::string suffix =
      R"(","hidden":false,"editable":false,"reachable":false,"activated":false,"enterKey":"previous"})";
  std::string body = prefix;
  for (size_t i = 0; i < MAX_TEXT_FIELD_BYTES; ++i)
    body += R"(\u0001)";
  body += suffix;
  ASSERT_EQ(body.size(), MAX_PAGE_REQUEST_BYTES);
  m_backend->m_observer->OnViewPageRequest(view, 1, body);
  ASSERT_TRUE(m_manager.GetViewTextField(view));
  EXPECT_EQ(m_manager.GetViewTextField(view)->text.size(), MAX_TEXT_FIELD_BYTES);
  EXPECT_TRUE(m_backend->m_pageAnswers[1].empty());

  m_backend->m_observer->OnViewPageRequest(view, 2, "kodi-text-focus:0");
  m_backend->m_observer->OnViewPageRequest(view, 3, body + "x");
  m_backend->m_observer->OnViewPageRequest(view, 4, body + "x");
  EXPECT_FALSE(m_manager.HasViewTextFocus(view));
  EXPECT_TRUE(m_backend->m_pageAnswers[3].empty());
  EXPECT_EQ(m_owner->m_pageRequests, 0U);

  const std::string text(MAX_TEXT_FIELD_BYTES - 1, 'v');
  const std::string oversized =
      R"(kodi-text-focus:1{"type":"text","editable":true,"text":")" + text + "\xc3\xa9\"}";
  m_backend->m_observer->OnViewPageRequest(view, 5, oversized);
  m_backend->m_observer->OnViewPageRequest(view, 6, oversized);
  ASSERT_TRUE(m_manager.HasViewTextFocus(view));
  ASSERT_TRUE(m_manager.GetViewTextField(view));
  EXPECT_TRUE(m_manager.GetViewTextField(view)->text.empty());
  EXPECT_FALSE(m_manager.GetViewTextField(view)->editable);
  const std::string output = log.Text();
  EXPECT_EQ(output.find(text), std::string::npos);
  EXPECT_EQ(output.find(body), std::string::npos);
  const size_t firstPage = output.find("refusing page request");
  ASSERT_NE(firstPage, std::string::npos);
  EXPECT_EQ(output.find("refusing page request", firstPage + 1), std::string::npos);
  const size_t firstField = output.find("refusing text field");
  ASSERT_NE(firstField, std::string::npos);
  EXPECT_EQ(output.find("refusing text field", firstField + 1), std::string::npos);
}

TEST_F(TestWebViewManager, BoundsDocumentAndResourceRequests)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  const CLogText log;
  WebDocumentRequest document;
  document.url = std::string(MAX_URL_BYTES, 'u');
  document.mimeType = std::string(MAX_MIME_TYPE_BYTES, 'm');
  document.cookies = std::string(MAX_COOKIE_HEADER_BYTES, 'c');
  m_backend->m_observer->OnViewDocumentRequest(view, 1, document);
  EXPECT_EQ(m_owner->m_documentRequests, 1U);
  EXPECT_TRUE(m_backend->m_documentAnswers[1]);
  document.url += 'u';
  m_backend->m_observer->OnViewDocumentRequest(view, 2, document);
  m_backend->m_observer->OnViewDocumentRequest(view, 3, document);
  EXPECT_FALSE(m_backend->m_documentAnswers[2]);
  document.url.pop_back();
  document.cookies += 'c';
  m_backend->m_observer->OnViewDocumentRequest(view, 4, document);
  m_backend->m_observer->OnViewDocumentRequest(view, 5, document);
  EXPECT_FALSE(m_backend->m_documentAnswers[4]);
  EXPECT_EQ(m_owner->m_documentRequests, 1U);
  document.cookies.pop_back();
  document.mimeType += 'm';
  m_backend->m_observer->OnViewDocumentRequest(view, 6, document);
  m_backend->m_observer->OnViewDocumentRequest(view, 7, document);
  EXPECT_FALSE(m_backend->m_documentAnswers[6]);
  EXPECT_EQ(m_owner->m_documentRequests, 1U);

  const std::string resource(MAX_URL_BYTES, 'r');
  m_backend->m_observer->OnViewResourceRequest(view, 8, resource);
  EXPECT_EQ(m_owner->m_resourceRequests, 1U);
  m_backend->m_observer->OnViewResourceRequest(view, 9, resource + "r");
  m_backend->m_observer->OnViewResourceRequest(view, 10, resource + "r");
  EXPECT_FALSE(m_backend->m_resourceAnswers[9]);
  EXPECT_EQ(m_owner->m_resourceRequests, 1U);
  const std::string output = log.Text();
  EXPECT_EQ(output.find(document.url), std::string::npos);
  EXPECT_EQ(output.find(document.cookies), std::string::npos);
  EXPECT_EQ(output.find(document.mimeType), std::string::npos);
  EXPECT_EQ(output.find(resource), std::string::npos);
  for (const std::string kind : {"document URL", "document MIME type", "cookies", "resource URL"})
  {
    const std::string needle = "refusing " + kind;
    const size_t first = output.find(needle);
    ASSERT_NE(first, std::string::npos);
    EXPECT_EQ(output.find(needle, first + 1), std::string::npos);
  }
}

TEST_F(TestWebViewManager, ProbesTheKeySystemsBeforeEveryOtherScript)
{
  WebViewSetup bridge;
  bridge.pageRequestPrompt = "__orb_bridge__";
  bridge.documentStartScripts.push_back({"owner();", true});
  const WebViewId withPrompt = m_manager.OpenView(bridge, m_owner);
  const WebViewId withoutPrompt = m_manager.OpenView(WebViewSetup(), m_owner);

  const WebViewSetup& opened = m_backend->m_opened[withPrompt];
  EXPECT_EQ(opened.pageRequestPrompt, "__orb_bridge__");
  ASSERT_EQ(opened.documentStartScripts.size(), 3U);
  EXPECT_EQ(opened.documentStartScripts[0].source,
            KeySystemsProbeScript("__orb_bridge__", KeySystemsSecretOf(opened)));
  EXPECT_FALSE(opened.documentStartScripts[0].allFrames);
  EXPECT_EQ(opened.documentStartScripts[2].source, "owner();");

  const WebViewSetup& other = m_backend->m_opened[withoutPrompt];
  ASSERT_FALSE(other.pageRequestPrompt.empty());
  ASSERT_EQ(other.documentStartScripts.size(), 2U);
  EXPECT_EQ(other.documentStartScripts[0].source,
            KeySystemsProbeScript(other.pageRequestPrompt, KeySystemsSecretOf(other)));
}

TEST_F(TestWebViewManager, GivesEveryViewAKeySystemsSecretOfItsOwn)
{
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);

  const std::string secret = KeySystemsSecretOf(m_backend->m_opened[first]);
  EXPECT_EQ(secret.size(), 32U);
  EXPECT_EQ(secret.find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_NE(secret, KeySystemsSecretOf(m_backend->m_opened[second]));
  for (const WebScript& script : m_backend->m_opened[first].documentStartScripts)
    EXPECT_EQ(script.source.find(secret) == std::string::npos,
              &script != &m_backend->m_opened[first].documentStartScripts.front());
}

TEST_F(TestWebViewManager, TakesEncryptedMediaFromTheFramesOfAViewWithoutIt)
{
  WebViewSetup withheld;
  withheld.encryptedMedia = false;
  withheld.documentStartScripts.push_back({"owner();", true});
  const WebViewId view = m_manager.OpenView(withheld, m_owner);
  const WebViewId other = m_manager.OpenView(WebViewSetup(), m_owner);

  const std::vector<WebScript>& scripts = m_backend->m_opened[view].documentStartScripts;
  ASSERT_EQ(scripts.size(), 4U);
  const WebViewSetup& opened = m_backend->m_opened[view];
  EXPECT_EQ(scripts[0].source,
            KeySystemsProbeScript(opened.pageRequestPrompt, KeySystemsSecretOf(opened)));
  EXPECT_EQ(scripts[1].source, WithheldEncryptedMediaScript());
  EXPECT_TRUE(scripts[1].allFrames);
  EXPECT_EQ(scripts[3].source, "owner();");
  EXPECT_FALSE(m_backend->m_opened[view].encryptedMedia);
  EXPECT_EQ(m_backend->m_opened[other].documentStartScripts.size(), 2U);
}

TEST_F(TestWebViewManager, KnowsWhetherATextFieldOfThePageHasTheFocus)
{
  WebViewSetup bridge;
  bridge.pageRequestPrompt = "__orb_bridge__";
  const WebViewId view = m_manager.OpenView(bridge, m_owner);
  const std::vector<WebScript>& scripts = m_backend->m_opened[view].documentStartScripts;
  const std::string reporter = TextFocusReportScript("__orb_bridge__");
  const auto it = std::ranges::find_if(scripts, [&reporter](const WebScript& script)
                                       { return script.source == reporter; });
  ASSERT_NE(it, scripts.end());
  EXPECT_TRUE(it->allFrames);
  EXPECT_FALSE(m_manager.HasViewTextFocus(view));

  const std::string field = R"(kodi-text-focus:1{"type":"text","editable":true,"reachable":true})";
  m_backend->m_observer->OnViewPageRequest(view, 1, field);
  EXPECT_TRUE(m_manager.HasViewTextFocus(view));
  EXPECT_EQ(m_backend->m_pageAnswers[1], "");
  m_backend->m_observer->OnViewPageRequest(view, 2, "kodi-text-focus:0");
  EXPECT_FALSE(m_manager.HasViewTextFocus(view));

  m_backend->m_observer->OnViewPageRequest(view, 3, field);
  m_backend->m_observer->OnViewNewDocument(view, "https://example.org/next");
  EXPECT_FALSE(m_manager.HasViewTextFocus(view));

  m_backend->m_observer->OnViewPageRequest(view, 4, field);
  m_manager.CloseView(view);
  EXPECT_FALSE(m_manager.HasViewTextFocus(view));
}

TEST_F(TestWebViewManager, TellsTheOwnerWhatTheFocusedTextFieldHolds)
{
  const std::string field =
      R"(kodi-text-focus:1{"type":"search","text":"kodi","editable":true,"reachable":true)";
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewPageRequest(view, 1, field + "}");
  const std::optional<WebTextField> focused = m_manager.GetViewTextField(view);
  ASSERT_TRUE(focused);
  EXPECT_EQ(focused->type, "search");
  EXPECT_EQ(focused->text, "kodi");
  EXPECT_TRUE(focused->editable);
  ASSERT_EQ(m_owner->m_textFields.size(), 1U);
  EXPECT_EQ(m_owner->m_textFields[0], focused);

  // the same report again tells nothing new; a tap on the field does, and is no state
  m_backend->m_observer->OnViewPageRequest(view, 2, field + "}");
  EXPECT_EQ(m_owner->m_textFields.size(), 1U);
  m_backend->m_observer->OnViewPageRequest(view, 3, field + R"(,"activated":true})");
  ASSERT_EQ(m_owner->m_textFields.size(), 2U);
  ASSERT_TRUE(m_owner->m_textFields[1]);
  EXPECT_TRUE(m_owner->m_textFields[1]->activated);
  EXPECT_FALSE(m_manager.GetViewTextField(view)->activated);

  m_backend->m_observer->OnViewNewDocument(view, "https://example.org/next");
  ASSERT_EQ(m_owner->m_textFields.size(), 3U);
  EXPECT_FALSE(m_owner->m_textFields[2]);
  EXPECT_FALSE(m_manager.GetViewTextField(view));
}

TEST_F(TestWebViewManager, EditsAFieldInAnotherOriginsFrameOnlyWhereTheBackendReachesIt)
{
  const std::string framed =
      R"(kodi-text-focus:1{"type":"text","editable":true,"reachable":false})";
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewPageRequest(view, 1, framed);
  EXPECT_FALSE(m_manager.GetViewTextField(view)->editable);

  m_backend->m_capabilities.insert(WebCapability::TEXT_ENTRY_IN_ANY_FRAME);
  m_backend->m_observer->OnViewPageRequest(view, 2, framed);
  EXPECT_TRUE(m_manager.GetViewTextField(view)->editable);
}

TEST_F(TestWebViewManager, EntersTextThroughAScriptOfThePageByDefault)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_scripts.clear();
  m_manager.EnterText(view, "kodi");
  m_manager.KeepTextFieldAbove(view, 0.5f);
  m_manager.KeepTextFieldAbove(view, 1.0f);

  ASSERT_EQ(m_backend->m_scripts.size(), 2U);
  EXPECT_EQ(m_backend->m_scripts[0], std::make_pair(view, TextEntryScript("kodi")));
  EXPECT_EQ(m_backend->m_scripts[1], std::make_pair(view, TextFieldAboveScript(0.5f)));
}

TEST_F(TestWebViewManager, TakesTheKeySystemsADocumentReports)
{
  WebViewSetup bridge;
  bridge.pageRequestPrompt = "__orb_bridge__";
  const WebViewId view = m_manager.OpenView(bridge, m_owner);
  EXPECT_TRUE(m_manager.GetViewKeySystems(view).empty());
  const WebViewSetup& opened = m_backend->m_opened[view];

  m_backend->m_observer->OnViewPageRequest(view, 1, KeySystemsReport(opened, "org.w3.clearkey="));
  m_backend->m_observer->OnViewPageRequest(view, 2, KeySystemsReport(opened, "org.w3.clearkey="));
  m_backend->m_observer->OnViewPageRequest(view, 3, "{}");

  const std::vector<WebKeySystem> clearKey = {{KEY_SYSTEM_CLEARKEY, ""}};
  EXPECT_EQ(m_manager.GetViewKeySystems(view), clearKey);
  EXPECT_EQ(m_owner->m_keySystems, std::vector<std::vector<WebKeySystem>>{clearKey});
  EXPECT_EQ(m_backend->m_pageAnswers[1], "");
  EXPECT_EQ(m_backend->m_pageAnswers[3], "answer to {}");

  m_backend->m_observer->OnViewPageRequest(view, 4, KeySystemsReport(opened, ""));
  EXPECT_TRUE(m_manager.GetViewKeySystems(view).empty());
  EXPECT_EQ(m_owner->m_keySystems.size(), 2U);

  m_backend->m_observer->OnViewPageRequest(view, 5, KeySystemsReport(opened, "org.w3.clearkey="));
  m_manager.CloseView(view);
  EXPECT_TRUE(m_manager.GetViewKeySystems(view).empty());
}

TEST_F(TestWebViewManager, NamesThePlatformsKeySystemsWithoutAskingThePage)
{
  const std::vector<WebKeySystem> playReady = {{"com.microsoft.playready.recommendation", ""}};
  m_backend->m_platformKeySystems = playReady;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  WebViewSetup withheld;
  withheld.encryptedMedia = false;
  const WebViewId other = m_manager.OpenView(withheld, m_owner);

  for (const WebScript& script : m_backend->m_opened[view].documentStartScripts)
    EXPECT_EQ(script.source.find("kodi-key-systems:"), std::string::npos);
  EXPECT_TRUE(m_manager.GetViewKeySystems(view).empty());

  m_backend->m_observer->OnViewNewDocument(view, "https://example.org/");
  m_backend->m_observer->OnViewNewDocument(other, "https://example.org/");
  EXPECT_EQ(m_manager.GetViewKeySystems(view), playReady);
  EXPECT_TRUE(m_manager.GetViewKeySystems(other).empty());

  m_backend->m_observer->OnViewNewDocument(view, "https://example.org/next");
  const std::vector<std::vector<WebKeySystem>> reported = {playReady, {}};
  EXPECT_EQ(m_owner->m_keySystems, reported);
}

TEST_F(TestWebViewManager, TakesNoKeySystemsForAViewWithoutEncryptedMedia)
{
  WebViewSetup withheld;
  withheld.encryptedMedia = false;
  const WebViewId view = m_manager.OpenView(withheld, m_owner);
  const WebViewSetup& opened = m_backend->m_opened[view];

  m_backend->m_observer->OnViewPageRequest(
      view, 1, KeySystemsReport(opened, "com.widevine.alpha=SW_SECURE_DECODE;org.w3.clearkey="));

  EXPECT_TRUE(m_manager.GetViewKeySystems(view).empty());
  EXPECT_EQ(m_owner->m_keySystems, std::vector<std::vector<WebKeySystem>>{{}});
  EXPECT_EQ(m_backend->m_pageAnswers[1], "");
}

TEST_F(TestWebViewManager, KeepsTheEnginesKeySystemsOfAViewWithoutEncryptedMedia)
{
  WebViewSetup withheld;
  withheld.encryptedMedia = false;
  const WebViewId view = m_manager.OpenView(withheld, m_owner);
  const WebViewSetup& opened = m_backend->m_opened[view];

  m_backend->m_observer->OnViewPageRequest(
      view, 1, KeySystemsReport(opened, "com.widevine.alpha=SW_SECURE_DECODE;org.w3.clearkey="));

  EXPECT_TRUE(m_manager.GetViewKeySystems(view).empty());
  const std::vector<WebKeySystem> engine = {{KEY_SYSTEM_WIDEVINE, "SW_SECURE_DECODE"},
                                            {KEY_SYSTEM_CLEARKEY, ""}};
  EXPECT_EQ(m_manager.GetEngineKeySystems(), engine);

  const std::vector<WebKeySystem> playReady = {{"com.microsoft.playready.recommendation", ""}};
  m_backend->m_platformKeySystems = playReady;
  EXPECT_EQ(m_manager.GetEngineKeySystems(), playReady);
}

TEST_F(TestWebViewManager, TakesTheKeySystemsOnlyWithTheSecretOfTheView)
{
  WebViewSetup bridge;
  bridge.pageRequestPrompt = "__orb_bridge__";
  const WebViewId view = m_manager.OpenView(bridge, m_owner);
  const WebViewId other = m_manager.OpenView(bridge, m_owner);
  m_backend->m_observer->OnViewPageRequest(
      view, 1, KeySystemsReport(m_backend->m_opened[view], "org.w3.clearkey="));
  const std::vector<WebKeySystem> clearKey = {{KEY_SYSTEM_CLEARKEY, ""}};
  ASSERT_EQ(m_manager.GetViewKeySystems(view), clearKey);

  const std::vector<std::string> reports = {
      "kodi-key-systems:", "kodi-key-systems:com.widevine.alpha=", "kodi-key-systems::",
      KeySystemsReport(m_backend->m_opened[other], "com.widevine.alpha=")};
  WebRequestId request = 1;
  for (const std::string& report : reports)
  {
    m_backend->m_observer->OnViewPageRequest(view, ++request, report);
    EXPECT_EQ(m_backend->m_pageAnswers[request], "") << report;
  }

  EXPECT_EQ(m_manager.GetViewKeySystems(view), clearKey);
  EXPECT_EQ(m_owner->m_keySystems, std::vector<std::vector<WebKeySystem>>{clearKey});
}

TEST_F(TestWebViewManager, LogsTheNamesOfTheKeySystemsAlone)
{
  WebViewSetup bridge;
  bridge.pageRequestPrompt = "__orb_bridge__";
  const WebViewId view = m_manager.OpenView(bridge, m_owner);
  const CLogText log;

  const std::string report =
      KeySystemsReport(m_backend->m_opened[view], "org.w3.clearkey=pagetext1;pagetext2=");
  m_backend->m_observer->OnViewPageRequest(view, 1, report);
  const std::string text = log.Text();

  EXPECT_NE(text.find(KEY_SYSTEM_CLEARKEY), std::string::npos);
  EXPECT_EQ(text.find("pagetext"), std::string::npos);
  EXPECT_EQ(text.find(KeySystemsSecretOf(m_backend->m_opened[view])), std::string::npos);
}

TEST_F(TestWebViewManager, KeepsPageRequestsFromAnOwnerThatTakesNone)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  const std::string report = KeySystemsReport(m_backend->m_opened[view], "");
  m_backend->m_observer->OnViewPageRequest(view, 1, "{}");
  m_backend->m_observer->OnViewPageRequest(view, 2, report);

  EXPECT_EQ(m_backend->m_pageAnswers[1], "");
  EXPECT_EQ(m_backend->m_pageAnswers[2], "");
  EXPECT_EQ(m_owner->m_keySystems, std::vector<std::vector<WebKeySystem>>{{}});
}

TEST_F(TestWebViewManager, AnswersRequestsOfAViewWithoutOwner)
{
  m_backend->m_observer->OnViewPageRequest(42, 1, "{}");
  m_backend->m_observer->OnViewDocumentRequest(42, 2, WebDocumentRequest());
  m_backend->m_observer->OnViewResourceRequest(42, 3, "orb://player");

  EXPECT_EQ(m_backend->m_pageAnswers[1], "");
  ASSERT_EQ(m_backend->m_documentAnswers.count(2), 1U);
  EXPECT_FALSE(m_backend->m_documentAnswers[2].has_value());
  ASSERT_EQ(m_backend->m_resourceAnswers.count(3), 1U);
  EXPECT_FALSE(m_backend->m_resourceAnswers[3].has_value());
  EXPECT_EQ(m_backend->m_observer->OnViewKey(42, WebKey(), true, false), WebKeyTarget::KODI);
}

TEST_F(TestWebViewManager, ClosesAView)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_TRUE(m_manager.IsViewOpen(view));
  m_manager.CloseView(view);
  EXPECT_FALSE(m_manager.IsViewOpen(view));
  m_backend->m_observer->OnViewClosed(view);
  m_backend->m_observer->OnViewNewDocument(view, "https://example.org/");

  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{view});
  EXPECT_TRUE(m_owner->m_closed.empty());
  EXPECT_TRUE(m_owner->m_documents.empty());
}

TEST_F(TestWebViewManager, TellsTheOwnerOfAViewTheEngineClosed)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewClosed(view);
  m_backend->m_observer->OnViewClosed(view);

  EXPECT_EQ(m_owner->m_closed, std::vector<WebViewId>{view});
  EXPECT_FALSE(m_manager.IsViewOpen(view));
}

TEST_F(TestWebViewManager, ForgetsAnUnavailableView)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewUnavailable(view, "no engine");

  EXPECT_FALSE(m_manager.IsViewOpen(view));
  EXPECT_TRUE(m_owner->m_closed.empty());
}

TEST_F(TestWebViewManager, ClosesAllViewsOnStop)
{
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.Stop();
  m_backend = nullptr;

  EXPECT_FALSE(m_manager.HasBackend());
  EXPECT_EQ(m_owner->m_closed, std::vector<WebViewId>{view});
  EXPECT_EQ(m_manager.OpenView(WebViewSetup(), m_owner), INVALID_WEB_VIEW);
}

TEST_F(TestWebViewManager, ClearsAStorageProfileUntilTheBackendReportsIt)
{
  m_manager.ClearStorage("webapp.test");
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"webapp.test"});

  // A backend started before the report hears of the profile again
  m_manager.Stop();
  auto backend = std::make_unique<CFakeWebBackend>();
  m_backend = backend.get();
  ASSERT_TRUE(m_manager.Start(std::move(backend), m_pageLayers));
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"webapp.test"});

  m_backend->m_observer->OnStorageCleared("webapp.test");
  m_manager.Stop();
  backend = std::make_unique<CFakeWebBackend>();
  m_backend = backend.get();
  ASSERT_TRUE(m_manager.Start(std::move(backend), m_pageLayers));
  EXPECT_TRUE(m_backend->m_cleared.empty());
}

TEST_F(TestWebViewManager, ClearsTheUsedStorageProfilesOfAFeature)
{
  WebViewSetup hbbtv;
  hbbtv.storageProfile = "hbbtv.00000011";
  WebViewSetup webapp;
  webapp.storageProfile = "webapp.test";
  const WebViewId hbbtvView = m_manager.OpenView(hbbtv, m_owner);
  m_manager.OpenView(webapp, m_owner);
  m_manager.CloseView(hbbtvView);

  m_manager.ClearStorageStartingWith("hbbtv.");
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"hbbtv.00000011"});

  m_backend->m_observer->OnStorageCleared("hbbtv.00000011");
  m_backend->m_observer->OnStorageCleared("webapp.test");
  m_manager.ClearStorageStartingWith("hbbtv.");
  EXPECT_EQ(m_backend->m_cleared.size(), 1U);
}

TEST_F(TestWebViewManager, ClearsTheProfileOfAViewThatWaitedForTheLastClear)
{
  WebViewSetup hbbtv;
  hbbtv.storageProfile = "hbbtv.00000011";
  m_manager.CloseView(m_manager.OpenView(hbbtv, m_owner));
  m_manager.ClearStorageStartingWith("hbbtv.");
  const WebViewId held = m_manager.OpenView(hbbtv, m_owner);
  m_backend->m_observer->OnStorageCleared("hbbtv.00000011");
  ASSERT_TRUE(m_backend->m_opened.contains(held));
  m_manager.CloseView(held);

  m_manager.ClearStorageStartingWith("hbbtv.");
  EXPECT_EQ(m_backend->m_cleared, (std::vector<std::string>{"hbbtv.00000011", "hbbtv.00000011"}));
}

TEST(TestWebViewManagerWithoutBackend, ClearsAStorageProfileAtTheNextStart)
{
  CWebViewManager manager;
  manager.ClearStorage("hbbtv.17");

  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  ASSERT_TRUE(manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));
  EXPECT_EQ(fake->m_cleared, std::vector<std::string>{"hbbtv.17"});
  fake->m_observer->OnStorageCleared("hbbtv.17");
}

TEST_F(TestWebViewManager, ClearsAStorageProfileOnceItsViewsAreClosed)
{
  WebViewSetup setup;
  setup.storageProfile = "webapp.test";
  const WebViewId closedByKodi = m_manager.OpenView(setup, m_owner);
  const WebViewId closedByEngine = m_manager.OpenView(setup, m_owner);

  m_manager.ClearStorage("webapp.test");
  m_manager.CloseView(closedByKodi);
  EXPECT_TRUE(m_backend->m_cleared.empty());

  m_backend->m_observer->OnViewClosed(closedByEngine);
  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{closedByKodi});
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"webapp.test"});
  m_backend->m_observer->OnStorageCleared("webapp.test");
}

TEST_F(TestWebViewManager, OpensTheViewsOfAStorageProfileOnceItsDataIsGone)
{
  WebViewSetup setup;
  setup.storageProfile = "webapp.test";
  m_manager.ClearStorage("webapp.test");
  const WebViewId view = m_manager.OpenView(setup, m_owner);
  const WebViewId closed = m_manager.OpenView(setup, m_owner);
  const WebViewId other = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.CloseView(closed);

  EXPECT_TRUE(m_manager.IsViewOpen(view));
  EXPECT_FALSE(m_backend->m_opened.contains(view));
  EXPECT_TRUE(m_backend->m_opened.contains(other));

  m_manager.ClearStorage("webapp.test");
  m_backend->m_observer->OnStorageCleared("webapp.test");
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"webapp.test"});
  ASSERT_TRUE(m_backend->m_opened.contains(view));
  EXPECT_EQ(m_backend->m_opened[view].storageProfile, "webapp.test");
  EXPECT_FALSE(m_backend->m_opened.contains(closed));
  EXPECT_TRUE(m_backend->m_closed.empty());
}

TEST_F(TestWebViewManager, ResumesTheClearAViewOfTheProfileWaitsFor)
{
  WebViewSetup setup;
  setup.storageProfile = "webapp.test";
  const WebViewId open = m_manager.OpenView(setup, m_owner);
  m_manager.ClearStorage("webapp.test");
  const WebViewId early = m_manager.OpenView(setup, m_owner);
  EXPECT_EQ(m_backend->m_clearsResumed, 0);

  m_manager.CloseView(open);
  const WebViewId late = m_manager.OpenView(setup, m_owner);
  EXPECT_EQ(m_backend->m_clearsResumed, 1);
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"webapp.test"});

  m_backend->m_observer->OnStorageCleared("webapp.test");
  EXPECT_TRUE(m_backend->m_opened.contains(early));
  EXPECT_TRUE(m_backend->m_opened.contains(late));
}

TEST_F(TestWebViewManager, OpensTheViewsHeldForAClearOnceTheNextEngineAnswersIt)
{
  CEngineLogBackend* backend = Restart<CEngineLogBackend>();
  WebViewSetup setup;
  setup.storageProfile = "webapp.test";
  m_manager.ClearStorage("webapp.test");
  backend->EndEngine();
  const WebViewId view = m_manager.OpenView(setup, m_owner);
  backend->AnswerClears();

  EXPECT_TRUE(backend->m_opened.contains(view)) << ::testing::PrintToString(backend->m_log);
  EXPECT_EQ(backend->m_cleared, std::vector<std::string>{"webapp.test"});
}

TEST_F(TestWebViewManager, HandsOverTheCdmBeforeTheClearsLeftFromTheLastRun)
{
  m_manager.ClearStorage("webapp.test");
  const CCdmEndsEngineBackend* backend = Restart<CCdmEndsEngineBackend>();
  EXPECT_EQ(backend->m_log, std::vector<std::string>{CEngineLogBackend::CLEAR + "webapp.test"});
}

TEST_F(TestWebViewManager, GrantsTheVideoLayerToTheShownViewWhileItsOwnerOffersIt)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);

  m_manager.OfferVideoLayer(view, true);
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());
  m_manager.SetViewVisible(view, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));
  EXPECT_EQ(m_manager.GetViewMediaPath(view), WebMediaPath::ENGINE);

  m_backend->m_observer->OnViewVideoLayer(view, true);
  EXPECT_EQ(m_owner->m_videoLayer, (Grants{{view, true}}));
  EXPECT_EQ(m_manager.GetViewMediaPath(view), WebMediaPath::VIDEO_LAYER);

  m_manager.OfferVideoLayer(view, false);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}, {view, false}}));
  m_backend->m_observer->OnViewVideoLayer(view, false);
  EXPECT_EQ(m_manager.GetViewMediaPath(view), WebMediaPath::ENGINE);
  EXPECT_EQ(m_owner->m_videoLayer, (Grants{{view, true}}));
  m_manager.UpdatePageVideo();
  EXPECT_EQ(m_owner->m_videoLayer, (Grants{{view, true}, {view, false}}));

  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, false);
  EXPECT_EQ(m_backend->m_videoLayerGrants,
            (Grants{{view, true}, {view, false}, {view, true}, {view, false}}));
}

TEST_F(TestWebViewManager, GrantsTheVideoLayerToNoViewButTheOneShownLast)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const auto other = std::make_shared<CFakeOwner>();
  const WebViewId page = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId overlay = m_manager.OpenView(WebViewSetup(), other);

  m_manager.OfferVideoLayer(page, true);
  m_manager.SetViewVisible(page, true);
  m_manager.SetViewVisible(overlay, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{page, true}, {page, false}}));

  m_manager.OfferVideoLayer(overlay, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{page, true}, {page, false}, {overlay, true}}));

  m_manager.CloseView(overlay);
  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{overlay});
  EXPECT_EQ(m_backend->m_videoLayerGrants,
            (Grants{{page, true}, {page, false}, {overlay, true}, {overlay, false}}));

  m_backend->m_observer->OnViewVideoLayer(overlay, false);
  EXPECT_TRUE(other->m_videoLayer.empty());
}

TEST_F(TestWebViewManager, WithdrawsTheVideoLayerFromAViewTheEngineClosed)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  m_backend->m_observer->OnViewVideoLayer(view, true);

  m_backend->m_observer->OnViewClosed(view);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}, {view, false}}));
  EXPECT_EQ(m_manager.GetViewMediaPath(view), WebMediaPath::ENGINE);
}

TEST_F(TestWebViewManager, IgnoresAnOfferForAViewItDoesNotHave)
{
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  m_manager.OfferVideoLayer(42, true);
  m_manager.SetViewVisible(42, true);
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());
}

// An engine that started with settings changed since, such as the render method, ends where no page
// runs in it, and the next view starts it with the settings as they are then
TEST_F(TestWebViewManager, EndsAStaleEngineAtOnceWhereNoViewIsOpen)
{
  m_backend->m_observer->OnEngineStale();
  EXPECT_EQ(m_backend->m_enginesStopped, 1);

  m_manager.OpenView(WebViewSetup(), m_owner);
  EXPECT_EQ(m_backend->m_enginesStopped, 1);
}

// A running page is never ended for a setting: the engine ends once the last view closed
TEST_F(TestWebViewManager, EndsAStaleEngineOnceItsLastViewClosed)
{
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnEngineStale();
  EXPECT_EQ(m_backend->m_enginesStopped, 0);

  m_backend->m_observer->OnViewClosed(first);
  EXPECT_EQ(m_backend->m_enginesStopped, 0);
  m_backend->m_observer->OnViewUnavailable(second, "gone");
  EXPECT_EQ(m_backend->m_enginesStopped, 1);

  m_backend->m_observer->OnViewClosed(second);
  EXPECT_EQ(m_backend->m_enginesStopped, 1);
}

// An engine that started again meanwhile, for another reason, has the settings as they are; the
// engine that ended reports its views gone before the next one reports what it can do
TEST_F(TestWebViewManager, KeepsAnEngineThatStartedAgainAfterTheSettingChanged)
{
  const WebViewId ended = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnEngineStale();
  const WebViewId next = m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnViewClosed(ended);
  m_backend->m_observer->OnEngineAbilities(WebEngineAbilities{});

  m_backend->m_observer->OnViewClosed(next);
  EXPECT_EQ(m_backend->m_enginesStopped, 0);
}

TEST_F(TestWebViewManager, EndsAStaleEngineOnlyOnceTheClearItWasAskedForIsAnswered)
{
  m_manager.ClearStorage("webapp.test");
  m_backend->m_observer->OnEngineStale();
  EXPECT_EQ(m_backend->m_enginesStopped, 0);

  m_backend->m_observer->OnStorageCleared("webapp.test");
  EXPECT_EQ(m_backend->m_enginesStopped, 1);
}

TEST_F(TestWebViewManager, EndsAStaleEngineWhoseLastViewClosedDuringAClearOnceTheClearIsAnswered)
{
  WebViewSetup setup;
  setup.storageProfile = "hbbtv.00000011";
  const WebViewId closed = m_manager.OpenView(setup, m_owner);
  m_backend->m_observer->OnEngineStale();
  m_manager.CloseView(closed);
  m_manager.ClearStorageStartingWith("hbbtv.");
  m_backend->m_observer->OnViewClosed(closed);
  EXPECT_EQ(m_backend->m_enginesStopped, 0);

  m_backend->m_observer->OnStorageCleared("hbbtv.00000011");
  EXPECT_EQ(m_backend->m_enginesStopped, 1);
}

TEST_F(TestWebViewManager, EndsNoEngineOfTheNextBackendForAnEngineStaleWhenItsBackendStopped)
{
  m_manager.OpenView(WebViewSetup(), m_owner);
  m_backend->m_observer->OnEngineStale();
  CFakeWebBackend* next = Restart<CFakeWebBackend>();

  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  next->m_observer->OnViewUnavailable(view, "the web engine ended");
  EXPECT_EQ(next->m_enginesStopped, 0);
}

TEST_F(TestWebViewManager, EndsNoEngineOfTheNextBackendForAnEngineReportedStaleWhileStopping)
{
  Restart<CStaleOnStopBackend>();
  CFakeWebBackend* next = Restart<CFakeWebBackend>();

  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  next->m_observer->OnViewUnavailable(view, "the web engine ended");
  EXPECT_EQ(next->m_enginesStopped, 0);
}

// A view opened while a stale engine ends would end with it; it goes to the next engine instead
TEST_F(TestWebViewManager, OpensAViewOpenedWhileAStaleEngineEndsOnceItHasEnded)
{
  CActsWhileStoppingBackend* backend = Restart<CActsWhileStoppingBackend>();
  WebViewId view = INVALID_WEB_VIEW;
  bool openedWhileStopping = true;
  backend->m_whileStopping = [this, backend, &view, &openedWhileStopping]
  {
    view = m_manager.OpenView(WebViewSetup(), m_owner);
    openedWhileStopping = backend->m_opened.contains(view);
  };

  backend->m_observer->OnEngineStale();
  EXPECT_EQ(backend->m_enginesStopped, 1);
  EXPECT_FALSE(openedWhileStopping);
  EXPECT_TRUE(backend->m_opened.contains(view));
}

TEST_F(TestWebViewManager, OpensNoViewClosedWhileAStaleEngineEnds)
{
  CActsWhileStoppingBackend* backend = Restart<CActsWhileStoppingBackend>();
  WebViewId view = INVALID_WEB_VIEW;
  backend->m_whileStopping = [this, &view]
  {
    view = m_manager.OpenView(WebViewSetup(), m_owner);
    m_manager.CloseView(view);
  };

  backend->m_observer->OnEngineStale();
  EXPECT_FALSE(backend->m_opened.contains(view));
  EXPECT_TRUE(backend->m_closed.empty());
}

// As with EGL picked over a display plane for Kodi's video: pages compose their video themselves
TEST_F(TestWebViewManager, GrantsTheVideoLayerOnlyWhereTheWindowSystemShowsPageVideo)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  m_pageLayers->m_caps.pageVideoOnVideoLayer = false;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);

  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  EXPECT_FALSE(m_manager.HasCapability(WebCapability::VIDEO_LAYER));
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());
  EXPECT_EQ(m_manager.GetViewMediaPath(view), WebMediaPath::ENGINE);

  m_pageLayers->m_caps.pageVideoOnVideoLayer = true;
  m_manager.SetViewVisible(view, false);
  m_manager.SetViewVisible(view, true);
  EXPECT_TRUE(m_manager.HasCapability(WebCapability::VIDEO_LAYER));
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));

  m_backend->m_capabilities.erase(WebCapability::VIDEO_LAYER);
  m_manager.OfferVideoLayer(view, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}, {view, false}}));
}

// An engine tells what it can do once it started, which may be after a view opened
TEST_F(TestWebViewManager, GrantsTheOfferedVideoLayerOnceTheEngineReportsItsFrames)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());

  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  WebEngineAbilities abilities;
  abilities.videoToKodi = true;
  m_backend->m_observer->OnEngineAbilities(abilities);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));
}

TEST_F(TestWebViewManager, WithdrawsTheVideoLayerWhereTheNewEngineCannotServeIt)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));

  m_backend->m_capabilities.erase(WebCapability::VIDEO_LAYER);
  m_backend->m_observer->OnEngineAbilities(WebEngineAbilities{});
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}, {view, false}}));
}

TEST_F(TestWebViewManager, ShowsTheVideoOfTheGrantedViewInThePageVideoWhateverItsOwner)
{
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const auto pool = std::make_shared<CTestFramePool>();
  const WebViewId other = m_manager.OpenView(WebViewSetup(), std::make_shared<CFakeOwner>());
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  const CRect rect(10.0f, 20.0f, 330.0f, 200.0f);

  m_backend->m_observer->OnViewVideoFrame(view, pool->Get(), WebVideoFormat());
  EXPECT_EQ(pool->m_returned, 1);
  EXPECT_TRUE(m_pageLayers->m_videos.empty());

  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  ASSERT_EQ(m_pageLayers->m_videos.size(), 1U);
  const std::shared_ptr<CFakePageVideo> video = m_pageLayers->m_videos.front();
  m_backend->m_observer->OnViewVideoRect(view, rect);
  m_backend->m_observer->OnViewVideoFrame(view, pool->Get(), WebVideoFormat());
  m_backend->m_observer->OnViewVideoFrame(other, pool->Get(), WebVideoFormat());
  m_backend->m_observer->OnViewVideoClear(view);
  EXPECT_EQ(video->m_videoRect, rect);
  EXPECT_EQ(video->m_frames, 1);
  EXPECT_EQ(video->m_clears, 1);
  EXPECT_EQ(pool->m_returned, 3);
  EXPECT_EQ(m_manager.GetViewVideoPicture(view), (WebVideoPicture{640, 360, 16.0f / 9.0f}));
  EXPECT_EQ(m_manager.GetViewVideoPicture(other), std::nullopt);

  m_manager.CloseView(view);
  m_backend->m_observer->OnViewVideoFrame(view, pool->Get(), WebVideoFormat());
  EXPECT_EQ(video->m_frames, 1);
  EXPECT_EQ(pool->m_returned, 4);
  EXPECT_EQ(m_manager.GetViewVideoPicture(view), std::nullopt);
}

// the page's video fills the rectangle the page reports through where the page is shown
TEST_F(TestWebViewManager, PlacesThePageVideoWhereThePageIs)
{
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const CRect pillarbox(240.0f, 0.0f, 1680.0f, 1080.0f);
  m_owner->m_pageRect = pillarbox;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  ASSERT_EQ(m_pageLayers->m_videos.size(), 1U);

  m_manager.PlacePageLayer();
  m_manager.UpdatePageVideo();
  EXPECT_EQ(m_pageLayers->m_videos.front()->m_pageRect, pillarbox);
  EXPECT_EQ(m_pageLayers->m_videos.front()->m_pageSize, CSize(1920.0f, 1080.0f));
}

// Kodi's own player takes the layer back only once the page flip that disabled the page video's
// plane dropped its bridge
TEST_F(TestWebViewManager, TellsTheOwnerOnceThePageVideoLeftTheLayer)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  m_backend->m_observer->OnViewVideoLayer(view, true);
  ASSERT_EQ(m_pageLayers->m_videos.size(), 1U);
  const std::shared_ptr<CFakePageVideo> video = m_pageLayers->m_videos.front();
  video->m_left = false;

  m_manager.OfferVideoLayer(view, false);
  m_backend->m_observer->OnViewVideoLayer(view, false);
  m_manager.UpdatePageVideo();
  EXPECT_TRUE(video->m_stopped);
  EXPECT_EQ(m_owner->m_videoLayer, (Grants{{view, true}}));

  m_manager.OfferVideoLayer(view, true);
  ASSERT_EQ(m_pageLayers->m_videos.size(), 2U);
  EXPECT_FALSE(m_pageLayers->m_videos.back()->m_stopped);

  video->m_left = true;
  m_manager.UpdatePageVideo();
  EXPECT_EQ(m_owner->m_videoLayer, (Grants{{view, true}, {view, false}}));
  m_manager.UpdatePageVideo();
  EXPECT_EQ(m_owner->m_videoLayer.size(), 2U);
}

// a title that starts while the web app is behind Home
TEST_F(TestWebViewManager, KeepsTheVideoLayerOfThePlayerViewWhileItIsHidden)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  m_backend->m_createViews = true;
  const auto pool = std::make_shared<CTestFramePool>();
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetPlayerView(view);
  m_manager.OfferVideoLayer(view, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));

  m_manager.SetViewVisible(view, true);
  m_manager.SetViewVisible(view, false);
  m_backend->m_observer->OnViewVideoFrame(view, pool->Get(), WebVideoFormat());
  m_manager.SetViewVisible(view, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));
  ASSERT_EQ(m_pageLayers->m_videos.size(), 1U);
  EXPECT_EQ(m_pageLayers->m_videos.front()->m_frames, 1);

  m_manager.SetViewVisible(view, false);
  m_manager.OfferVideoLayer(view, false);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}, {view, false}}));
  m_manager.OfferVideoLayer(view, true);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}, {view, false}, {view, true}}));
  m_manager.CloseView(view);
  EXPECT_EQ(m_backend->m_videoLayerGrants,
            (Grants{{view, true}, {view, false}, {view, true}, {view, false}}));
}

TEST_F(TestWebViewManager, GrantsTheVideoLayerToTheViewSetAsThePlayerView)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  m_backend->m_createViews = true;
  const WebViewId first = m_manager.OpenView(WebViewSetup(), m_owner);
  const WebViewId second = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(first, true);
  m_manager.OfferVideoLayer(second, true);
  m_manager.SetPlayerView(first);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{first, true}}));

  m_manager.SetPlayerView(second);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{first, true}, {first, false}, {second, true}}));
  m_manager.SetPlayerView(INVALID_WEB_VIEW);
  EXPECT_EQ(m_backend->m_videoLayerGrants,
            (Grants{{first, true}, {first, false}, {second, true}, {second, false}}));
}

// a player view opened but not yet created
TEST_F(TestWebViewManager, GrantsThePlayerViewTheVideoLayerOnceTheBackendCreatedIt)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetPlayerView(view);
  m_manager.OfferVideoLayer(view, true);
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());

  m_backend->m_observer->OnViewCreated(view);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));
}

// the backend opens a view waiting for its storage profile to clear only once the data is gone,
// and drops a grant for a view it has not opened
TEST_F(TestWebViewManager, GrantsAPlayerViewWaitingForItsStorageProfileOnceItIsCreated)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  WebViewSetup setup;
  setup.storageProfile = "webapp.test";
  m_manager.ClearStorage("webapp.test");
  const WebViewId view = m_manager.OpenView(setup, m_owner);
  m_manager.SetPlayerView(view);
  m_manager.OfferVideoLayer(view, true);
  EXPECT_FALSE(m_backend->m_opened.contains(view));
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());

  m_backend->m_createViews = true;
  m_backend->m_observer->OnStorageCleared("webapp.test");
  ASSERT_TRUE(m_backend->m_opened.contains(view));
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));
}

// An HbbTV application of a web app hides itself in the web player's view: its video keeps the
// layer and shows where the renderer places it
TEST_F(TestWebViewManager, KeepsTheVideoLayerOfAPlayerViewItsPageHides)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  m_backend->m_createViews = true;
  m_owner->m_pageRect = CRect(240.0f, 0.0f, 1680.0f, 1080.0f);
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetPlayerView(view);
  m_manager.OfferVideoLayer(view, true);
  m_manager.SetViewVisible(view, true);
  m_manager.PlacePageLayer();
  m_manager.UpdatePageVideo();
  ASSERT_EQ(m_pageLayers->m_videos.size(), 1U);
  const std::shared_ptr<CFakePageVideo> video = m_pageLayers->m_videos.front();
  EXPECT_EQ(video->m_pageRect, m_owner->m_pageRect);

  m_manager.SetViewVisible(view, false);
  m_manager.UpdatePageVideo();
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{view, true}}));
  EXPECT_FALSE(video->m_stopped);
  EXPECT_TRUE(video->m_pageRect.IsEmpty());
}

// live TV: an HbbTV application's view is no player's, so its hidden view loses the layer
TEST_F(TestWebViewManager, WithdrawsTheVideoLayerFromAHiddenViewThatIsNoPlayerView)
{
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  m_backend->m_createViews = true;
  const WebViewId app = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.OfferVideoLayer(app, true);
  m_manager.SetViewVisible(app, true);
  m_manager.SetViewVisible(app, false);
  EXPECT_EQ(m_backend->m_videoLayerGrants, (Grants{{app, true}, {app, false}}));

  const WebViewId player = m_manager.OpenView(WebViewSetup(), m_owner);
  m_manager.SetPlayerView(player);
  m_manager.SetViewVisible(app, true);
  m_manager.SetViewVisible(app, false);
  EXPECT_EQ(m_backend->m_videoLayerGrants,
            (Grants{{app, true}, {app, false}, {app, true}, {app, false}}));
}

// A window system states in its capabilities what its window has, from the window's creation on:
// a page with a video fares as they say and no other way, also after Home and back
TEST_F(TestWebViewManager, ShowsAPageAndItsVideoAsTheCapabilitiesOfTheWindowSay)
{
  using namespace KODI::WINDOWING;
  using Grants = std::vector<std::pair<WebViewId, bool>>;
  struct Row
  {
    PageLayerCaps caps;
    PageSource source;
    bool shows;
    bool grants;
  };
  const PageSource buffers{{}, {PageBufferKind::DMA_BUF}};
  const PageSource nativeView{NativeViewKind::ANDROID_VIEW, {}};
  const std::vector<Row> rows = {
      {{{}, {PageBufferKind::DMA_BUF}, true, true}, buffers, true, true},
      {{{}, {PageBufferKind::DMA_BUF}, false, false}, buffers, true, false},
      {{{NativeViewKind::ANDROID_VIEW}, {}, false, false, TopLayerKind::OPENGL},
       nativeView,
       true,
       false},
      {{}, buffers, false, false}};
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  const auto pool = std::make_shared<CTestFramePool>();

  for (const Row& row : rows)
  {
    m_pageLayers->m_caps = row.caps;
    m_backend->m_pageSource = row.source;
    m_backend->m_videoLayerGrants.clear();
    m_pageLayers->m_videos.clear();

    const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
    EXPECT_EQ(view != INVALID_WEB_VIEW, row.shows);
    m_manager.OfferVideoLayer(view, true);
    for (int show = 0; show < 2; ++show)
    {
      m_manager.SetViewVisible(view, true);
      EXPECT_EQ(m_backend->m_visible[view], row.shows);
      m_backend->m_observer->OnViewVideoFrame(view, pool->Get(), WebVideoFormat());
      m_manager.SetViewVisible(view, false);
    }

    const Grants granted = {{view, true}, {view, false}, {view, true}, {view, false}};
    EXPECT_EQ(m_backend->m_videoLayerGrants, row.grants ? granted : Grants());
    ASSERT_EQ(m_pageLayers->m_videos.size(), row.grants ? 2U : 0U);
    for (const auto& video : m_pageLayers->m_videos)
      EXPECT_EQ(video->m_frames, 1);
    m_manager.CloseView(view);
  }
}

TEST(TestWebStorageProfileKey, DiffersBetweenNamesAndKodiProfiles)
{
  const std::string key = StorageProfileKey("webapp.test");
  EXPECT_EQ(key.size(), 20U);
  EXPECT_EQ(StorageProfileKey("webapp.test"), key);
  EXPECT_NE(StorageProfileKey("webapp.other"), key);

  const std::string kodiProfile = CSpecialProtocol::TranslatePath("special://profile/");
  CSpecialProtocol::SetProfilePath(kodiProfile + "profiles/other/");
  const std::string otherKey = StorageProfileKey("webapp.test");
  CSpecialProtocol::SetProfilePath(kodiProfile);
  EXPECT_NE(otherKey, key);
}

TEST_F(TestWebViewManager, SendsTheRemotesOkAsEnterAndTableKeysAsTheirRemoteKeys)
{
  using SentKeys = std::vector<std::tuple<WebViewId, WebRemoteKey, bool>>;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  WebKey ok;
  ok.keysym.sym = XBMCK_OK;
  WebKey pause;
  pause.keysym.sym = XBMCK_PAUSE;
  WebKey next;
  next.keysym.sym = XBMCK_NEXT;
  WebKey a;
  a.keysym.sym = XBMCK_a;

  EXPECT_FALSE(m_manager.SendKeyInPlaceOf(view, a, true, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, ok, true, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, ok, true, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, ok, false, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, ok, false, true));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, pause, true, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, pause, false, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, next, true, false));
  EXPECT_TRUE(m_manager.SendKeyInPlaceOf(view, next, false, true));

  EXPECT_EQ(m_backend->m_keys, (SentKeys{{view, WebRemoteKey::ENTER, true},
                                         {view, WebRemoteKey::ENTER, true},
                                         {view, WebRemoteKey::ENTER, false},
                                         {view, WebRemoteKey::ENTER, true},
                                         {view, WebRemoteKey::ENTER, false},
                                         {view, WebRemoteKey::PAUSE, true},
                                         {view, WebRemoteKey::PAUSE, false},
                                         {view, WebRemoteKey::NEXT, true},
                                         {view, WebRemoteKey::NEXT, true},
                                         {view, WebRemoteKey::NEXT, false}}));
}

TEST_F(TestWebViewManager, SendsEveryKeyTheTableKnowsInPlaceOfItsKey)
{
  using SentKeys = std::vector<std::tuple<WebViewId, WebRemoteKey, bool>>;
  const WebViewId view = m_manager.OpenView(WebViewSetup(), m_owner);
  for (int sym = 0; sym <= 0xFFFF; ++sym)
  {
    WebKey key;
    key.keysym.sym = static_cast<XBMCKey>(sym);
    key.code = sym;
    m_backend->m_keys.clear();
    const bool sent = m_manager.SendKeyInPlaceOf(view, key, true, false);
    const std::optional<WebRemoteKey> remoteKey = WebRemoteKeyFor(static_cast<XBMCKey>(sym));
    const SentKeys expected = remoteKey ? SentKeys{{view, *remoteKey, true}} : SentKeys{};
    EXPECT_EQ(sent, remoteKey.has_value()) << "key " << sym;
    EXPECT_EQ(m_backend->m_keys, expected) << "key " << sym;
  }
}
