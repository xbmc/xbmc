/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "addons/Addon.h"
#include "addons/Repository.h"
#include "addons/WebApp.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "guilib/test/TestGUIStubs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/XBMC_vkeys.h"
#include "input/keymaps/keyboard/KeyIDs.h"
#include "input/keymaps/remote/IRRemoteIDs.h"
#include "language/LangInfo.h"
#include "language/Language.h"
#include "language/LanguageTag.h"
#include "language/Territory.h"
#include "pvr/dialogs/GUIDialogPVRRemoteKeys.h"
#include "pvr/guilib/PVRGUIActionsHbbTV.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVKeyPolicy.h"
#include "pvr/hbbtv/AITParser.h"
#include "pvr/hbbtv/PVRHbbTV.h"
#include "pvr/hbbtv/PVRHbbTVKeys.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML2.h"
#include "web/WebApp.h"
#include "web/WebInputLimits.h"
#include "web/WebKeySystems.h"
#include "web/WebViewManager.h"
#include "web/filters/ContentFilterLists.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebBackend.h"
#include "web/test/LogText.h"
#include "windowing/GraphicContext.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace PVR;
using namespace KODI::WEB;
using KODI::LANGUAGE::CLanguage;
using KODI::LANGUAGE::CLanguageTag;
using KODI::LANGUAGE::CTerritory;

namespace
{
constexpr const char* APP_URL = "http://hbbtv.example.org/app/index.html";

// A web app whose start URL is the application's page, with the given elements
std::shared_ptr<ADDON::CAddon> WebAppOfPageAddon(const std::string& elements,
                                                 const std::string& id = "webapp.test",
                                                 const std::string& imports = "")
{
  const std::string xml = R"xml(<addon id=")xml" + id + R"xml(" name="Test" version="1.0.0">)xml" +
                          imports + R"xml(<extension point="kodi.webapp" starturl=")xml" + APP_URL +
                          R"xml(">)xml" + elements + "</extension></addon>";
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return std::make_shared<ADDON::CWebApp>(
      ADDON::CAddonInfoBuilder::Generate(doc.RootElement(), ADDON::RepositoryDirInfo{}));
}

// The view such a web app sets up
WebViewSetup WebAppOfPage(const std::string& elements)
{
  WebViewSetup setup;
  std::string failed;
  EXPECT_TRUE(WebAppViewSetup(*WebAppOfPageAddon(elements), setup, failed));
  return setup;
}

// to the screen pixel, as aspect ratios in float are inexact
void ExpectRect(const CRect& actual, const CRect& expected)
{
  EXPECT_NEAR(actual.x1, expected.x1, 0.5f);
  EXPECT_NEAR(actual.y1, expected.y1, 0.5f);
  EXPECT_NEAR(actual.x2, expected.x2, 0.5f);
  EXPECT_NEAR(actual.y2, expected.y2, 0.5f);
}

// The graphics context of a window system without a mode describes a 1280x720 screen.
class TestPVRGUIHbbTVApplication : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_winSystem.GetGfxContext().SetViewWindow(0.0f, 0.0f, 1280.0f, 720.0f);
    CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Clear();
    ForgetStorageProfiles();
    auto backend = std::make_unique<CFakeWebBackend>();
    backend->m_createViews = true;
    m_backend = backend.get();
    ASSERT_TRUE(Views().Start(std::move(backend), m_pageLayers));
  }

  void TearDown() override
  {
    Views().Stop();
    ForgetStorageProfiles();
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  static CWebViewManager& Views()
  {
    return *CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>();
  }

  WebViewId Open()
  {
    m_view = Views().OpenView(m_application->Setup("hbbtv.00000011"), m_application);
    return m_view;
  }

  // the setup as the backend gets it, of a view of another application opened with it
  WebViewSetup OpenedWith(const WebViewSetup& setup)
  {
    const WebViewId view =
        Views().OpenView(setup, std::make_shared<CPVRGUIHbbTVApplication>(APP_URL));
    WebViewSetup opened = m_backend->m_opened[view];
    Views().CloseView(view);
    return opened;
  }

  // a request of the application's polyfill, which carries the application's secret
  std::string Request(const std::string& json)
  {
    return Request(json, m_application->BridgeSecret());
  }

  std::string Request(const std::string& json, const std::string& secret)
  {
    return PageRequest(WithSecret(json, secret));
  }

  std::string PageRequest(const std::string& body)
  {
    m_backend->m_observer->OnViewPageRequest(m_view, ++m_request, body);
    return m_backend->m_pageAnswers[m_request];
  }

  void ReportKeySystems(const std::string& entries)
  {
    PageRequest(KeySystemsReport(m_backend->m_opened[m_view], entries));
  }

  static std::string WithSecret(const std::string& json, const std::string& secret)
  {
    CVariant request;
    if (!CJSONVariantParser::Parse(json, request) || !request.isObject())
      return json;
    request["token"]["secret"] = secret;
    std::string body;
    CJSONVariantWriter::Write(request, body, true);
    return body;
  }

  // A shown application above a broadcast of m_broadcast, whose placements m_placed records
  void ShowAboveBroadcast(const WebViewSetup& webApp = {})
  {
    auto place = [placed = m_placed](const CRect& window, bool) { placed->push_back(window); };
    m_application = std::make_shared<CPVRGUIHbbTVApplication>(
        APP_URL, true, std::vector<WebKeySystem>{}, place, [this] { return m_broadcast; });
    m_view = Views().OpenView(m_application->Setup("hbbtv.00000011", webApp), m_application);
    Request(R"({"method":"Manager.showApplication"})");
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  CPVRGUIHbbTVApplication::BroadcastPicture m_broadcast;
  const std::shared_ptr<std::vector<CRect>> m_placed{std::make_shared<std::vector<CRect>>()};
  CFakeWebBackend* m_backend{nullptr};
  std::shared_ptr<CFakePageLayers> m_pageLayers{std::make_shared<CFakePageLayers>()};
  std::shared_ptr<CPVRGUIHbbTVApplication> m_application{
      std::make_shared<CPVRGUIHbbTVApplication>(APP_URL)};
  WebViewId m_view{INVALID_WEB_VIEW};
  WebRequestId m_request{0};
};
} // unnamed namespace

TEST_F(TestPVRGUIHbbTVApplication, SetsUpAnOverlayViewForTheApplicationPlane)
{
  const WebViewSetup setup = m_application->Setup("hbbtv.00000011");

  EXPECT_EQ(setup.storageProfile, "hbbtv.00000011");
  EXPECT_TRUE(setup.transparent);
  EXPECT_EQ(setup.viewportWidth, 1280U);
  EXPECT_EQ(setup.viewportHeight, 720U);
  EXPECT_EQ(setup.pageRequestPrompt, "__orb_bridge__");
  EXPECT_EQ(setup.ownedSchemes, std::vector<std::string>{"orb"});
  EXPECT_TRUE(setup.documentRequests);
  EXPECT_TRUE(StringUtils::StartsWith(setup.userAgent, "HbbTV/1.6.1 ("));
  EXPECT_TRUE(StringUtils::EndsWith(setup.userAgent, " FakeWebKit/1.0"));
  ASSERT_EQ(setup.loadHeaders.size(), 1U);
  EXPECT_EQ(setup.loadHeaders.front().first, "Accept");
  EXPECT_TRUE(StringUtils::StartsWith(setup.loadHeaders.front().second,
                                      "application/vnd.hbbtv.xhtml+xml,"));
  ASSERT_FALSE(setup.documentStartScripts.empty());
  EXPECT_TRUE(setup.documentStartScripts.front().allFrames);
}

// The polyfill loads its player page where the engine serves it, at a secure origin where the
// engine keeps encrypted media from a scheme of Kodi's
TEST_F(TestPVRGUIHbbTVApplication, NamesThePlayerPageWhereTheEngineServesIt)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  ASSERT_EQ(m_application->Setup("hbbtv.00000011").documentStartScripts.size(), 2U);
  EXPECT_NE(m_application->Setup("hbbtv.00000011")
                .documentStartScripts.back()
                .source.find(R"(document.kodiPlayerUrl="orb://player";)"),
            std::string::npos);

  m_backend->m_ownedSchemeOrigin = "https://kodi.test";
  const WebViewSetup setup = m_application->Setup("hbbtv.00000011");
  ASSERT_EQ(setup.documentStartScripts.size(), 2U);
  EXPECT_FALSE(setup.documentStartScripts.back().allFrames);
  EXPECT_NE(setup.documentStartScripts.back().source.find(
                R"(document.kodiPlayerUrl="https://kodi.test/orb/player";)"),
            std::string::npos);
  EXPECT_EQ(setup.ownedSchemes, std::vector<std::string>{"orb"});
}

TEST_F(TestPVRGUIHbbTVApplication, AWebAppOfThePageSetsUpTheViewAsItsOwn)
{
  WebViewSetup webApp =
      WebAppOfPage(R"xml(<useragent>Mozilla/5.0 (SMART-TV) WebApp/1.0</useragent>)xml"
                   R"xml(<viewport width="1440" height="1080"/>)xml");
  webApp.documentStartScripts.push_back({"window.app = true;", true});
  webApp.contentFilterLists.emplace_back("easyprivacy");

  m_view = Views().OpenView(m_application->Setup("hbbtv.00000011", webApp), m_application);
  const WebViewSetup& setup = m_backend->m_opened[m_view];

  EXPECT_EQ(setup.storageProfile, "hbbtv.00000011");
  EXPECT_EQ(setup.userAgent, "Mozilla/5.0 (SMART-TV) WebApp/1.0");
  EXPECT_EQ(setup.viewportWidth, 1440U);
  EXPECT_EQ(setup.viewportHeight, 1080U);
  ASSERT_FALSE(setup.documentStartScripts.empty());
  EXPECT_EQ(setup.documentStartScripts.back().source, "window.app = true;");
  EXPECT_EQ(setup.contentFilterLists, std::vector<std::string>{"easyprivacy"});
  EXPECT_EQ(setup.pageRequestPrompt, "__orb_bridge__");
}

TEST_F(TestPVRGUIHbbTVApplication, AWebAppOfThePageThatNamesNoneKeepsTheHbbTVDefaults)
{
  m_view =
      Views().OpenView(m_application->Setup("hbbtv.00000011", WebAppOfPage("")), m_application);
  const WebViewSetup& setup = m_backend->m_opened[m_view];

  EXPECT_TRUE(StringUtils::StartsWith(setup.userAgent, "HbbTV/1.6.1 ("));
  EXPECT_EQ(setup.viewportWidth, 1280U);
  EXPECT_EQ(setup.viewportHeight, 720U);
  EXPECT_FALSE(setup.softwareVideoDecoding);
}

TEST_F(TestPVRGUIHbbTVApplication, AWebAppOfThePageMayAllowSoftwareVideoDecoding)
{
  WebViewSetup webApp;
  webApp.softwareVideoDecoding = true;
  m_view = Views().OpenView(m_application->Setup("hbbtv.00000011", webApp), m_application);

  EXPECT_TRUE(m_backend->m_opened[m_view].softwareVideoDecoding);
}

TEST_F(TestPVRGUIHbbTVApplication, AWebAppOfThePageChoosesTheUplink)
{
  WebViewSetup webApp;
  webApp.uplink = "wg0";
  m_view = Views().OpenView(m_application->Setup("hbbtv.00000011", webApp), m_application);

  EXPECT_EQ(m_backend->m_opened[m_view].uplink, "wg0");
}

// A 1440x1080 viewport is a 4:3 page, which Kodi's view settings put at 160,0 960x720
TEST_F(TestPVRGUIHbbTVApplication, TheBroadcastIsPlacedInTheViewportOfTheWebApp)
{
  m_broadcast.aspect = 4.0f / 3.0f;
  WebViewSetup webApp;
  webApp.viewportWidth = 1440;
  webApp.viewportHeight = 1080;
  ShowAboveBroadcast(webApp);

  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":0,"y":0,"width":720,"height":540}})");
  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":0,"y":0,"width":1440,"height":1080}})");

  ASSERT_EQ(m_placed->size(), 3U);
  ExpectRect(m_placed->at(0), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
  ExpectRect(m_placed->at(1), CRect(160.0f, 0.0f, 640.0f, 360.0f));
  ExpectRect(m_placed->at(2), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
}

TEST_F(TestPVRGUIHbbTVApplication, LaysTheApplicationOutAsThePlayersViewModeSays)
{
  ShowAboveBroadcast();
  Views().PlacePageLayer();
  ASSERT_EQ(m_pageLayers->m_created.size(), 1U);
  const std::shared_ptr<CFakePageLayer> layer = m_pageLayers->m_created.front().lock();
  ASSERT_TRUE(layer);
  ASSERT_FALSE(layer->m_destinations.empty());
  ExpectRect(layer->m_destinations.back(), CRect(0.0f, 0.0f, 1280.0f, 720.0f));

  m_broadcast.videoSettings.m_ViewMode = ViewModeStretch4x3;
  Views().PlacePageLayer();
  ExpectRect(layer->m_destinations.back(), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
}

// The application's rectangle is in its plane, which the page's rectangle maps onto the screen
TEST_F(TestPVRGUIHbbTVApplication, ScalesTheBroadcastThroughThePageRectangle)
{
  m_broadcast.aspect = 16.0f / 9.0f;
  ShowAboveBroadcast();
  Views().PlacePageLayer();
  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":640,"y":0,"width":640,"height":360}})");
  ASSERT_FALSE(m_placed->empty());
  ExpectRect(m_placed->back(), CRect(640.0f, 0.0f, 1280.0f, 360.0f));

  m_broadcast.videoSettings.m_ViewMode = ViewModeStretch4x3;
  Views().PlacePageLayer();
  ExpectRect(m_placed->back(), CRect(640.0f, 0.0f, 1120.0f, 360.0f));
}

// The application's object shows the broadcast by its aspect ratio, 480x360 of 640x360 for 4:3,
// which a stretch of the page then deforms with the page
TEST_F(TestPVRGUIHbbTVApplication, KeepsTheBroadcastsAspectInTheApplicationsRectangle)
{
  m_broadcast.aspect = 4.0f / 3.0f;
  ShowAboveBroadcast();
  Views().PlacePageLayer();
  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":640,"y":0,"width":640,"height":360}})");
  ASSERT_FALSE(m_placed->empty());
  ExpectRect(m_placed->back(), CRect(720.0f, 0.0f, 1200.0f, 360.0f));

  m_broadcast.videoSettings.m_ViewMode = ViewModeStretch4x3;
  Views().PlacePageLayer();
  ExpectRect(m_placed->back(), CRect(700.0f, 0.0f, 1060.0f, 360.0f));
}

TEST_F(TestPVRGUIHbbTVApplication, FitsTheBroadcastToThePageWithoutARectangle)
{
  m_broadcast.aspect = 4.0f / 3.0f;
  ShowAboveBroadcast();

  ASSERT_EQ(m_placed->size(), 1U);
  ExpectRect(m_placed->back(), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
}

TEST_F(TestPVRGUIHbbTVApplication, LeavesTheBroadcastToKodiWhileTheApplicationIsHidden)
{
  ShowAboveBroadcast();
  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":640,"y":0,"width":640,"height":360}})");
  ASSERT_FALSE(m_placed->empty());
  EXPECT_FALSE(m_placed->back().IsEmpty());

  Request(R"({"method":"Manager.hideApplication"})");
  EXPECT_TRUE(m_placed->back().IsEmpty());
}

TEST_F(TestPVRGUIHbbTVApplication, LoadsTheApplicationOnceTheViewIsCreated)
{
  const WebViewId view = Open();

  ASSERT_EQ(m_backend->m_urls.size(), 1U);
  EXPECT_EQ(m_backend->m_urls.front(), std::make_pair(view, std::string(APP_URL)));
}

TEST_F(TestPVRGUIHbbTVApplication, AcceptsTheKeysOfTheRequestedKeySet)
{
  Open();
  EXPECT_FALSE(m_application->AcceptsKey(HBBTV::KEYCODE_RED));

  EXPECT_EQ(Request(R"({"method":"Manager.setKeyValue","params":{"value":17}})"),
            R"({"result":17})");

  EXPECT_TRUE(m_application->AcceptsKey(HBBTV::KEYCODE_RED));
  EXPECT_TRUE(m_application->AcceptsKey(HBBTV::KEYCODE_UP));
  EXPECT_FALSE(m_application->AcceptsKey(HBBTV::KEYCODE_GREEN));
  EXPECT_FALSE(m_application->AcceptsKey('1'));
  EXPECT_EQ(Request(R"({"method":"Manager.getKeyValues"})"), R"({"result":17})");
}

TEST_F(TestPVRGUIHbbTVApplication, KeepsTheKeySetForAnUndefinedValue)
{
  Open();
  Request(R"({"method":"Manager.setKeyValue","params":{"value":1}})");

  EXPECT_EQ(Request(R"({"method":"Manager.setKeyValue","params":{}})"), R"({"result":1})");
}

TEST_F(TestPVRGUIHbbTVApplication, StartsEveryDocumentWithoutKeys)
{
  Open();
  Request(R"({"method":"Manager.setKeyValue","params":{"value":1}})");

  m_backend->m_observer->OnViewNewDocument(m_view, APP_URL);

  EXPECT_FALSE(m_application->AcceptsKey(HBBTV::KEYCODE_RED));
}

TEST_F(TestPVRGUIHbbTVApplication, KeepsTheViewWhenTheApplicationHandsOver)
{
  Open();
  const std::string next = "http://hbbtv.example.org/other/";

  EXPECT_EQ(Request(R"({"method":"Manager.createApplication","params":{"url":")" + next + R"("}})"),
            R"({"result":true})");
  Request(R"({"method":"Manager.destroyApplication"})");

  EXPECT_EQ(m_backend->m_urls.back(), std::make_pair(m_view, next));
  EXPECT_TRUE(m_backend->m_closed.empty());
  EXPECT_TRUE(Views().IsViewOpen(m_view));
}

TEST_F(TestPVRGUIHbbTVApplication, ShowsAndHidesTheView)
{
  Open();

  Request(R"({"method":"Manager.hideApplication"})");
  ASSERT_TRUE(m_backend->m_visible.contains(m_view));
  EXPECT_FALSE(m_backend->m_visible[m_view]);
  Request(R"({"method":"Manager.showApplication"})");
  EXPECT_TRUE(m_backend->m_visible[m_view]);
}

TEST_F(TestPVRGUIHbbTVApplication, SendsKeysAsKeyEvents)
{
  Open();
  m_application->SendKey(HBBTV::KEYCODE_BLUE);

  ASSERT_EQ(m_backend->m_scripts.size(), 2U);
  EXPECT_NE(m_backend->m_scripts[0].second.find("'keydown'"), std::string::npos);
  EXPECT_NE(m_backend->m_scripts[1].second.find("'keyup'"), std::string::npos);
}

TEST_F(TestPVRGUIHbbTVApplication, LeavesKeysWithBrowserCodesToTheBackend)
{
  Open();
  CPVRGUIHbbTVKeyPolicy policy(*m_application);
  WebKey key;

  key.keysym.sym = XBMCK_UP;
  EXPECT_FALSE(policy.DeliverKey(key, true, false));
  key.keysym.sym = XBMCK_RETURN;
  EXPECT_FALSE(policy.DeliverKey(key, false, true));
  key.keysym.sym = XBMCK_5;
  EXPECT_FALSE(policy.DeliverKey(key, true, false));
  EXPECT_TRUE(m_backend->m_scripts.empty());
}

TEST_F(TestPVRGUIHbbTVApplication, DeliversKeysWithoutBrowserCodesAsHbbTVCodes)
{
  Open();
  CPVRGUIHbbTVKeyPolicy policy(*m_application);
  WebKey key;
  key.keysym.sym = XBMCK_RED;

  EXPECT_TRUE(policy.DeliverKey(key, false, true));

  ASSERT_EQ(m_backend->m_scripts.size(), 2U);
  EXPECT_NE(m_backend->m_scripts[0].second.find("'keydown'"), std::string::npos);
  EXPECT_NE(m_backend->m_scripts[0].second.find(std::to_string(HBBTV::KEYCODE_RED)),
            std::string::npos);
  EXPECT_NE(m_backend->m_scripts[1].second.find("'keyup'"), std::string::npos);
}

TEST_F(TestPVRGUIHbbTVApplication, KnowsWhenATextFieldOfThePageHasTheFocus)
{
  Open();
  CPVRGUIHbbTVKeyPolicy policy(*m_application);
  EXPECT_FALSE(policy.PageHasTextFocus());

  Request(R"(kodi-text-focus:1{"type":"text","editable":true,"reachable":true})");
  EXPECT_TRUE(policy.PageHasTextFocus());
  Request("kodi-text-focus:0");
  EXPECT_FALSE(policy.PageHasTextFocus());
}

TEST(TestPVRGUIHbbTVKeyPolicy, MapsKodiKeysToHbbTVCodes)
{
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_7), '7');
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_KP_ENTER), HBBTV::KEYCODE_ENTER);
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_g), HBBTV::KEYCODE_GREEN);
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_MEDIA_STOP), HBBTV::KEYCODE_STOP);
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_F1), 0);
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_OK), HBBTV::KEYCODE_ENTER);
  EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(XBMCK_BROWSER_BACK), HBBTV::KEYCODE_BACK);
}

TEST(TestGUIDialogPVRRemoteKeys, ChoosesTheKeyOfEveryActionItOffers)
{
  const std::map<int, int> codes = {
      {REMOTE_0, '0'},
      {REMOTE_1, '1'},
      {REMOTE_2, '2'},
      {REMOTE_3, '3'},
      {REMOTE_4, '4'},
      {REMOTE_5, '5'},
      {REMOTE_6, '6'},
      {REMOTE_7, '7'},
      {REMOTE_8, '8'},
      {REMOTE_9, '9'},
      {ACTION_TELETEXT_RED, HBBTV::KEYCODE_RED},
      {ACTION_TELETEXT_GREEN, HBBTV::KEYCODE_GREEN},
      {ACTION_TELETEXT_YELLOW, HBBTV::KEYCODE_YELLOW},
      {ACTION_TELETEXT_BLUE, HBBTV::KEYCODE_BLUE},
      {ACTION_PLAYER_REWIND, HBBTV::KEYCODE_REWIND},
      {ACTION_PLAYER_PLAY, HBBTV::KEYCODE_PLAY},
      {ACTION_PAUSE, HBBTV::KEYCODE_PAUSE},
      {ACTION_STOP, HBBTV::KEYCODE_STOP},
      {ACTION_PLAYER_FORWARD, HBBTV::KEYCODE_FAST_FWD},
  };
  for (int id = 0; id <= 1100; ++id)
  {
    const auto code = codes.find(id);
    EXPECT_EQ(CGUIDialogPVRRemoteKeys::VirtualKeyForAction(id),
              code != codes.end() ? code->second : 0)
        << "action " << id;
  }
}

TEST(TestPVRGUIHbbTVKeyPolicy, GivesTheKeyOfEveryActionItsHbbTVCode)
{
  const std::map<int, int> codes = {
      {ACTION_MOVE_LEFT, HBBTV::KEYCODE_LEFT},
      {ACTION_MOVE_RIGHT, HBBTV::KEYCODE_RIGHT},
      {ACTION_MOVE_UP, HBBTV::KEYCODE_UP},
      {ACTION_MOVE_DOWN, HBBTV::KEYCODE_DOWN},
      {ACTION_SELECT_ITEM, HBBTV::KEYCODE_ENTER},
      {ACTION_ENTER, HBBTV::KEYCODE_ENTER},
      {ACTION_NAV_BACK, HBBTV::KEYCODE_BACK},
      {REMOTE_0, '0'},
      {REMOTE_1, '1'},
      {REMOTE_2, '2'},
      {REMOTE_3, '3'},
      {REMOTE_4, '4'},
      {REMOTE_5, '5'},
      {REMOTE_6, '6'},
      {REMOTE_7, '7'},
      {REMOTE_8, '8'},
      {REMOTE_9, '9'},
      {ACTION_TELETEXT_RED, HBBTV::KEYCODE_RED},
      {ACTION_TELETEXT_GREEN, HBBTV::KEYCODE_GREEN},
      {ACTION_TELETEXT_YELLOW, HBBTV::KEYCODE_YELLOW},
      {ACTION_TELETEXT_BLUE, HBBTV::KEYCODE_BLUE},
      {ACTION_PLAYER_PLAY, HBBTV::KEYCODE_PLAY},
      {ACTION_PAUSE, HBBTV::KEYCODE_PAUSE},
      {ACTION_PLAYER_PLAYPAUSE, HBBTV::KEYCODE_PLAY_PAUSE},
      {ACTION_STOP, HBBTV::KEYCODE_STOP},
      {ACTION_PLAYER_REWIND, HBBTV::KEYCODE_REWIND},
      {ACTION_PLAYER_FORWARD, HBBTV::KEYCODE_FAST_FWD},
  };
  for (int id = 0; id <= 1100; ++id)
  {
    const auto code = codes.find(id);
    EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyForAction(id),
              code != codes.end() ? code->second : 0)
        << "action " << id;
  }
}

TEST(TestPVRGUIHbbTVKeyPolicy, GivesEveryRemoteKeyItsHbbTVCode)
{
  const std::vector<std::pair<WebRemoteKey, int>> codes = {
      {WebRemoteKey::LEFT, HBBTV::KEYCODE_LEFT},
      {WebRemoteKey::RIGHT, HBBTV::KEYCODE_RIGHT},
      {WebRemoteKey::UP, HBBTV::KEYCODE_UP},
      {WebRemoteKey::DOWN, HBBTV::KEYCODE_DOWN},
      {WebRemoteKey::ENTER, HBBTV::KEYCODE_ENTER},
      {WebRemoteKey::BACK, HBBTV::KEYCODE_BACK},
      {WebRemoteKey::PAGE_UP, 0},
      {WebRemoteKey::PAGE_DOWN, 0},
      {WebRemoteKey::DIGIT_0, '0'},
      {WebRemoteKey::DIGIT_1, '1'},
      {WebRemoteKey::DIGIT_2, '2'},
      {WebRemoteKey::DIGIT_3, '3'},
      {WebRemoteKey::DIGIT_4, '4'},
      {WebRemoteKey::DIGIT_5, '5'},
      {WebRemoteKey::DIGIT_6, '6'},
      {WebRemoteKey::DIGIT_7, '7'},
      {WebRemoteKey::DIGIT_8, '8'},
      {WebRemoteKey::DIGIT_9, '9'},
      {WebRemoteKey::RED, HBBTV::KEYCODE_RED},
      {WebRemoteKey::GREEN, HBBTV::KEYCODE_GREEN},
      {WebRemoteKey::YELLOW, HBBTV::KEYCODE_YELLOW},
      {WebRemoteKey::BLUE, HBBTV::KEYCODE_BLUE},
      {WebRemoteKey::PLAY, HBBTV::KEYCODE_PLAY},
      {WebRemoteKey::PAUSE, HBBTV::KEYCODE_PAUSE},
      {WebRemoteKey::PLAY_PAUSE, HBBTV::KEYCODE_PLAY_PAUSE},
      {WebRemoteKey::STOP, HBBTV::KEYCODE_STOP},
      {WebRemoteKey::FAST_FORWARD, HBBTV::KEYCODE_FAST_FWD},
      {WebRemoteKey::REWIND, HBBTV::KEYCODE_REWIND},
  };
  for (const auto& [key, code] : codes)
    EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyOf(key), code) << "key " << static_cast<int>(key);
}

TEST(TestPVRGUIHbbTVKeyPolicy, GivesEveryKodiKeyItsHbbTVCode)
{
  const std::map<XBMCKey, int> codes = {
      {XBMCK_0, '0'},
      {XBMCK_1, '1'},
      {XBMCK_2, '2'},
      {XBMCK_3, '3'},
      {XBMCK_4, '4'},
      {XBMCK_5, '5'},
      {XBMCK_6, '6'},
      {XBMCK_7, '7'},
      {XBMCK_8, '8'},
      {XBMCK_9, '9'},
      {XBMCK_LEFT, HBBTV::KEYCODE_LEFT},
      {XBMCK_UP, HBBTV::KEYCODE_UP},
      {XBMCK_RIGHT, HBBTV::KEYCODE_RIGHT},
      {XBMCK_DOWN, HBBTV::KEYCODE_DOWN},
      {XBMCK_RETURN, HBBTV::KEYCODE_ENTER},
      {XBMCK_KP_ENTER, HBBTV::KEYCODE_ENTER},
      {XBMCK_OK, HBBTV::KEYCODE_ENTER},
      {XBMCK_BACKSPACE, HBBTV::KEYCODE_BACK},
      {XBMCK_BROWSER_BACK, HBBTV::KEYCODE_BACK},
      {XBMCK_RED, HBBTV::KEYCODE_RED},
      {XBMCK_r, HBBTV::KEYCODE_RED},
      {XBMCK_GREEN, HBBTV::KEYCODE_GREEN},
      {XBMCK_g, HBBTV::KEYCODE_GREEN},
      {XBMCK_YELLOW, HBBTV::KEYCODE_YELLOW},
      {XBMCK_y, HBBTV::KEYCODE_YELLOW},
      {XBMCK_BLUE, HBBTV::KEYCODE_BLUE},
      {XBMCK_b, HBBTV::KEYCODE_BLUE},
      {XBMCK_PLAY, HBBTV::KEYCODE_PLAY},
      {XBMCK_PAUSE, HBBTV::KEYCODE_PAUSE},
      {XBMCK_MEDIA_PLAY_PAUSE, HBBTV::KEYCODE_PLAY_PAUSE},
      {XBMCK_MEDIA_STOP, HBBTV::KEYCODE_STOP},
      {XBMCK_STOP, HBBTV::KEYCODE_STOP},
      {XBMCK_MEDIA_REWIND, HBBTV::KEYCODE_REWIND},
      {XBMCK_MEDIA_FASTFORWARD, HBBTV::KEYCODE_FAST_FWD},
  };
  for (int sym = 0; sym <= 0xFFFF; ++sym)
  {
    const auto key = static_cast<XBMCKey>(sym);
    const auto code = codes.find(key);
    EXPECT_EQ(CPVRGUIHbbTVKeyPolicy::VirtualKeyFor(key), code != codes.end() ? code->second : 0)
        << "key " << sym;
  }
}

namespace
{
using SentKeys = std::vector<std::tuple<WebViewId, WebRemoteKey, bool>>;

WebKey KeyOf(XBMCKey sym, int code)
{
  WebKey key;
  key.code = code;
  key.keysym.sym = sym;
  return key;
}
} // unnamed namespace

TEST_F(TestPVRGUIHbbTVApplication, TheRemotesOkReachesThePageAsEnterWhereItAskedForIt)
{
  constexpr int KEY_OK_CODE = 352;
  Open();
  CPVRGUIHbbTVKeyPolicy policy(*m_application);
  const WebKey ok = KeyOf(XBMCK_OK, KEY_OK_CODE);
  EXPECT_FALSE(policy.PageWantsKey(ok));
  EXPECT_FALSE(policy.KeepsPress(ok, false));

  Request(R"({"method":"Manager.setKeyValue","params":{"value":16}})");
  EXPECT_TRUE(policy.PageWantsKey(ok));
  EXPECT_TRUE(policy.DeliverKey(ok, true, false));
  EXPECT_TRUE(policy.DeliverKey(ok, false, false));
  EXPECT_TRUE(policy.DeliverKey(ok, false, true));

  EXPECT_EQ(m_backend->m_keys, (SentKeys{{m_view, WebRemoteKey::ENTER, true},
                                         {m_view, WebRemoteKey::ENTER, false},
                                         {m_view, WebRemoteKey::ENTER, true},
                                         {m_view, WebRemoteKey::ENTER, false}}));
  EXPECT_TRUE(m_backend->m_scripts.empty());
}

TEST_F(TestPVRGUIHbbTVApplication, TheRemotesBackReachesThePageAsBackWhereItAskedForIt)
{
  constexpr int KEY_BACK_CODE = 158;
  Open();
  CPVRGUIHbbTVKeyPolicy policy(*m_application);
  const WebKey back = KeyOf(XBMCK_BROWSER_BACK, KEY_BACK_CODE);
  EXPECT_FALSE(policy.PageWantsKey(back));

  Request(R"({"method":"Manager.setKeyValue","params":{"value":16}})");
  EXPECT_TRUE(policy.PageWantsKey(back));
  EXPECT_TRUE(policy.DeliverKey(back, true, false));
  EXPECT_TRUE(policy.DeliverKey(back, false, false));

  ASSERT_EQ(m_backend->m_scripts.size(), 2U);
  EXPECT_NE(m_backend->m_scripts[0].second.find("'keydown'"), std::string::npos);
  EXPECT_NE(m_backend->m_scripts[0].second.find(std::to_string(HBBTV::KEYCODE_BACK)),
            std::string::npos);
  EXPECT_NE(m_backend->m_scripts[1].second.find("'keyup'"), std::string::npos);
  EXPECT_TRUE(m_backend->m_keys.empty());
}

TEST_F(TestPVRGUIHbbTVApplication, AnswersAnInvalidRequestWithAnError)
{
  Open();

  EXPECT_EQ(Request("{"), R"({"error":"InvalidRequest"})");
}

TEST_F(TestPVRGUIHbbTVApplication, LogsOnlyKodisOwnFactsOfARequest)
{
  Open();
  const CLogText log;

  Request(R"({"method":"Manager.getKeyValues"})");
  Request(R"({"method":"pagetext1"})");
  Request(R"({"pagetext2":1})");
  Request(
      R"({"method":"Manager.createApplication","params":{"url":"dvb://current.ait/pagetext3"}})");
  Request(R"({"method":"Manager.setKeyValue","params":{"value":1445}})");
  PageRequest(R"({"method":"Manager.getKeyValues","token":{"secret":"pagetext4"}})");
  PageRequest("pagetext5");
  const std::string text = log.Text();

  EXPECT_NE(text.find("Manager.getKeyValues"), std::string::npos);
  EXPECT_NE(text.find("Manager.createApplication"), std::string::npos);
  EXPECT_NE(text.find("unhandled method"), std::string::npos);
  EXPECT_NE(text.find("invalid request"), std::string::npos);
  EXPECT_EQ(text.find("pagetext"), std::string::npos);
  EXPECT_EQ(text.find("5a5"), std::string::npos);
  EXPECT_EQ(text.find(m_application->BridgeSecret()), std::string::npos);
}

namespace
{
bool IsRandomToken(const std::string& token)
{
  return token.size() == 32 && token.find_first_not_of("0123456789abcdef") == std::string::npos;
}

size_t Occurrences(const std::string& text, const std::string& part)
{
  size_t count = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
    ++count;
  return count;
}

std::string SecretMember(const std::string& secret)
{
  return R"("secret":")" + secret + R"(")";
}

std::string ParentOriginScript(const std::string& origin)
{
  return R"(document.kodiParentOrigin=")" + origin + R"(";)";
}

constexpr const char* SET_KEY_VALUE = R"({"method":"Manager.setKeyValue","params":{"value":1}})";
constexpr const char* SECURITY_ERROR = R"({"error":"SecurityError"})";
} // unnamed namespace

TEST_F(TestPVRGUIHbbTVApplication, AnswersARequestOnlyWithTheSecretOfThisStart)
{
  Open();
  const std::string other = CPVRGUIHbbTVApplication(APP_URL).BridgeSecret();
  const std::string shortened = m_application->BridgeSecret().substr(1);

  EXPECT_EQ(PageRequest(SET_KEY_VALUE), SECURITY_ERROR);
  EXPECT_EQ(Request(SET_KEY_VALUE, other), SECURITY_ERROR);
  EXPECT_EQ(Request(SET_KEY_VALUE, ""), SECURITY_ERROR);
  EXPECT_EQ(Request(SET_KEY_VALUE, shortened), SECURITY_ERROR);
  EXPECT_EQ(PageRequest(R"({"token":"x","method":"Manager.setKeyValue","params":{"value":1}})"),
            SECURITY_ERROR);
  EXPECT_FALSE(m_application->AcceptsKey(HBBTV::KEYCODE_RED));

  EXPECT_EQ(Request(SET_KEY_VALUE), R"({"result":1})");
  EXPECT_TRUE(m_application->AcceptsKey(HBBTV::KEYCODE_RED));
}

TEST_F(TestPVRGUIHbbTVApplication, BoundsPageRequestsBeforeTheHbbTVParser)
{
  Open();
  std::string url = "https://example.org/";
  url.append(MAX_URL_BYTES - url.size(), 'a');
  ASSERT_EQ(url.size(), MAX_URL_BYTES);
  const std::string request = WithSecret(
      R"({"token":{"appId":1,"uri":")" + url + R"(","origin":")" + url +
          R"("},"method":"Manager.createApplication","params":{"url":")" + url + R"("}})",
      m_application->BridgeSecret());
  ASSERT_EQ(request.size(), 143U + 3 * MAX_URL_BYTES);
  EXPECT_EQ(PageRequest(request), R"({"result":true})");

  const CLogText log;
  const std::string start = R"({"pagetext":")";
  const std::string end = R"("})";
  const std::string onePast =
      start + std::string(MAX_PAGE_REQUEST_BYTES + 1 - start.size() - end.size(), 'x') + end;
  ASSERT_EQ(onePast.size(), MAX_PAGE_REQUEST_BYTES + 1);
  EXPECT_TRUE(PageRequest(onePast).empty());
  EXPECT_EQ(log.Text().find("pagetext"), std::string::npos);
}

TEST_F(TestPVRGUIHbbTVApplication, RefusesNestedBridgeRequestsAndAcceptsTextFocusAtTheByteBound)
{
  Open();
  const std::string nested =
      WithSecret(R"({"method":"Manager.setKeyValue","params":{"value":{"nested":1}}})",
                 m_application->BridgeSecret());
  EXPECT_EQ(PageRequest(nested), R"({"error":"InvalidRequest"})");

  const std::string marker = R"(kodi-text-focus:1{"type":"textarea","text":")";
  const std::string suffix = R"(","hidden":false,"editable":false})";
  std::string report = marker;
  for (size_t i = 0; i < MAX_TEXT_FIELD_BYTES; ++i)
    report += R"(\u0001)";
  report += suffix;
  report.append(MAX_PAGE_REQUEST_BYTES - report.size(), ' ');
  ASSERT_EQ(report.size(), MAX_PAGE_REQUEST_BYTES);
  EXPECT_TRUE(PageRequest(report).empty());
}

TEST_F(TestPVRGUIHbbTVApplication, AcceptsTheParentalControlRatingRequestDepth)
{
  Open();
  const std::string answer = Request(
      R"({"method":"ParentalControl.isRatingBlocked","params":{"scheme":"dvb-si","region":"GBR","value":12}})");
  EXPECT_NE(answer, R"({"error":"InvalidRequest"})");
}

TEST_F(TestPVRGUIHbbTVApplication, EveryApplicationHasASecretOfItsOwn)
{
  const CPVRGUIHbbTVApplication again(APP_URL);

  EXPECT_TRUE(IsRandomToken(m_application->BridgeSecret()));
  EXPECT_TRUE(IsRandomToken(again.BridgeSecret()));
  EXPECT_NE(m_application->BridgeSecret(), again.BridgeSecret());
}

TEST_F(TestPVRGUIHbbTVApplication, ThePolyfillAloneCarriesTheSecret)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  m_backend->m_ownedSchemeOrigin = "https://kodi.test";
  const WebViewSetup setup = m_application->Setup("hbbtv.00000011");
  const std::string& secret = m_application->BridgeSecret();
  ASSERT_EQ(setup.documentStartScripts.size(), 2U);

  const std::string& polyfill = setup.documentStartScripts.back().source;
  EXPECT_FALSE(setup.documentStartScripts.back().allFrames);
  EXPECT_EQ(Occurrences(polyfill, secret), 1U);
  EXPECT_EQ(Occurrences(polyfill, SecretMember(secret)), 1U);
  EXPECT_EQ(Occurrences(setup.documentStartScripts.front().source, secret), 0U);
  EXPECT_EQ(Occurrences(setup.userAgent, secret), 0U);
  for (const auto& [name, value] : setup.loadHeaders)
    EXPECT_EQ(Occurrences(name + value, secret), 0U);
  EXPECT_EQ(Occurrences(Views().GetOwnedSchemeUrl("orb", "player"), secret), 0U);
}

TEST_F(TestPVRGUIHbbTVApplication, ThePlayerPageCarriesTheSecretWithTheOriginOfTheMainDocument)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  Open();
  const std::string& secret = m_application->BridgeSecret();
  const std::string player = "orb://player?base=https://elsewhere.example.com/";

  const std::optional<WebResource> early = m_application->OnViewResourceRequest(m_view, player);
  ASSERT_TRUE(early);
  EXPECT_EQ(Occurrences(early->body, secret), 0U);
  EXPECT_EQ(Occurrences(early->body, "document.kodiParentOrigin="), 0U);

  m_backend->m_observer->OnViewNewDocument(m_view, "https://hbbtv.example.org:8443/app/a.html?x=1");
  const std::optional<WebResource> page = m_application->OnViewResourceRequest(m_view, player);
  ASSERT_TRUE(page);
  EXPECT_EQ(Occurrences(page->body, SecretMember(secret)), 1U);
  EXPECT_EQ(Occurrences(page->body, secret), 1U);
  EXPECT_EQ(Occurrences(page->body, ParentOriginScript("https://hbbtv.example.org:8443")), 1U);
  EXPECT_EQ(Occurrences(page->body, ParentOriginScript("https://elsewhere.example.com")), 0U);

  m_backend->m_observer->OnViewNewDocument(m_view, "http://other.example.net/index.html");
  const std::optional<WebResource> next = m_application->OnViewResourceRequest(m_view, player);
  ASSERT_TRUE(next);
  EXPECT_EQ(Occurrences(next->body, ParentOriginScript("http://other.example.net")), 1U);
}

TEST_F(TestPVRGUIHbbTVApplication, ThePlayerPageHasNoSecretForAHostlessMainDocument)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  Open();
  const std::string& secret = m_application->BridgeSecret();
  const std::string player = "orb://player?base=https://elsewhere.example.com/";

  for (const std::string url : {"", "about:blank", "data:text/html,hello", "file:///app.html"})
  {
    SCOPED_TRACE(url);
    m_backend->m_observer->OnViewNewDocument(m_view, "https://hbbtv.example.org:8443/app/a.html");
    m_backend->m_observer->OnViewNewDocument(m_view, url);
    const std::optional<WebResource> page = m_application->OnViewResourceRequest(m_view, player);
    ASSERT_TRUE(page);
    EXPECT_EQ(Occurrences(page->body, secret), 0U);
    EXPECT_EQ(Occurrences(page->body, "document.kodiParentOrigin="), 0U);
  }
}

TEST_F(TestPVRGUIHbbTVApplication, BoundsPlayerResourceUrls)
{
  const std::string prefix = "orb://player?base=";
  const std::string player = prefix + std::string(MAX_URL_BYTES, 'a');
  const std::string ordinary(MAX_URL_BYTES, 'a');

  EXPECT_TRUE(m_application->ResourceUrlWithinBounds(ordinary));
  EXPECT_FALSE(m_application->ResourceUrlWithinBounds(ordinary + 'a'));
  EXPECT_TRUE(m_application->ResourceUrlWithinBounds(player));
  EXPECT_FALSE(m_application->ResourceUrlWithinBounds(player + 'a'));
  EXPECT_FALSE(m_application->ResourceUrlWithinBounds("orb://other?base=" + ordinary));
}

TEST_F(TestPVRGUIHbbTVApplication, BoundsPlayerResourceUrlsThroughTheManager)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  Open();
  const CLogText log;
  const std::string base = "https://example.org/pagetext/";
  const std::string player =
      "orb://player?base=" + base + std::string(MAX_URL_BYTES - base.size(), 'a');
  m_backend->m_observer->OnViewResourceRequest(m_view, ++m_request, player);
  ASSERT_TRUE(m_backend->m_resourceAnswers.at(m_request));
  m_backend->m_observer->OnViewResourceRequest(m_view, ++m_request, player + 'a');
  EXPECT_FALSE(m_backend->m_resourceAnswers.at(m_request));
  EXPECT_EQ(log.Text().find("pagetext"), std::string::npos);
}

TEST_F(TestPVRGUIHbbTVApplication, OversizedNewDocumentClearsThePlayerParentOrigin)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  Open();
  const CLogText log;
  const std::string origin = "https://hbbtv.example.org";
  const std::string path = "/pagetext/";
  const std::string document =
      origin + path + std::string(MAX_URL_BYTES - origin.size() - path.size(), 'a');
  const std::string player = "orb://player?base=https://example.org/";
  m_backend->m_observer->OnViewNewDocument(m_view, document);
  const auto page = m_application->OnViewResourceRequest(m_view, player);
  ASSERT_TRUE(page);
  EXPECT_EQ(Occurrences(page->body, ParentOriginScript(origin)), 1U);
  EXPECT_EQ(Occurrences(page->body, SecretMember(m_application->BridgeSecret())), 1U);

  m_backend->m_observer->OnViewNewDocument(m_view, document + 'a');
  m_backend->m_observer->OnViewNewDocument(m_view, document + 'a');
  const auto next = m_application->OnViewResourceRequest(m_view, player);
  ASSERT_TRUE(next);
  EXPECT_EQ(Occurrences(next->body, "document.kodiParentOrigin="), 0U);
  EXPECT_EQ(Occurrences(next->body, m_application->BridgeSecret()), 0U);
  const std::string output = log.Text();
  EXPECT_EQ(output.find("pagetext"), std::string::npos);
  const std::string refusal = "refusing new document URL of view " + std::to_string(m_view) +
                              ", size " + std::to_string(MAX_URL_BYTES + 1);
  EXPECT_EQ(Occurrences(output, refusal), 1U);
}

TEST_F(TestPVRGUIHbbTVApplication, ThePlayerPageIsServedForNoStore)
{
#if !defined(HAS_WEB_BACKEND)
  GTEST_SKIP() << "the polyfill is part of a build with a web backend";
#endif
  Open();
  m_backend->m_observer->OnViewNewDocument(m_view, "https://hbbtv.example.org/app/a.html");

  const std::optional<WebResource> page =
      m_application->OnViewResourceRequest(m_view, "orb://player?base=https://hbbtv.example.org/");
  ASSERT_TRUE(page);
  EXPECT_TRUE(page->noStore);
}

TEST_F(TestPVRGUIHbbTVApplication, LogsOncePerStartThatRequestsWithoutTheSecretAreRefused)
{
  Open();
  const CLogText log;

  PageRequest(R"({"method":"Manager.getKeyValues","token":{"secret":"pagetext1"}})");
  PageRequest(R"({"method":"Manager.getKeyValues"})");
  const std::string text = log.Text();

  EXPECT_EQ(Occurrences(text, "requests without the application's secret"), 1U);
  EXPECT_EQ(text.find("pagetext"), std::string::npos);
}

TEST(TestPVRGUIHbbTVLocale, AnswersWithTheLanguagesAndCountryChosen)
{
  CLanguage language;
  language.SetUI(CLanguageTag::Parse("en-GB"));
  ASSERT_TRUE(language.SetAudio("de"));
  ASSERT_TRUE(language.SetSubtitle("fr"));
  const CTerritory country{CTerritory::FromCode("AT")};
  const auto answer = [&](const std::string& method)
  { return CPVRGUIHbbTVApplication::LocaleResult(method, language, country); };

  EXPECT_EQ(answer("Configuration.getPreferredAudioLanguage").asString(), "deu");
  EXPECT_EQ(answer("Configuration.getPreferredAudioLanguage47").asString(), "de");
  EXPECT_EQ(answer("Configuration.getPreferredSubtitleLanguage").asString(), "fra");
  EXPECT_EQ(answer("Configuration.getPreferredSubtitleLanguage47").asString(), "fr");
  EXPECT_EQ(answer("Configuration.getPreferredUILanguage").asString(), "eng");
  EXPECT_EQ(answer("Configuration.getCountryId").asString(), "AUT");
  EXPECT_TRUE(answer("Configuration.getSubtitlesEnabled").isNull());
}

TEST(TestPVRGUIHbbTVLocale, AnswersWithTheInterfaceLanguageWhereNoneIsChosen)
{
  CLanguage language;
  language.SetUI(CLanguageTag::Parse("de-AT"));
  ASSERT_TRUE(language.SetAudio("mediadefault"));
  ASSERT_TRUE(language.SetSubtitle("none"));
  const auto answer = [&](const std::string& method)
  { return CPVRGUIHbbTVApplication::LocaleResult(method, language, CTerritory{}); };

  EXPECT_EQ(answer("Configuration.getPreferredAudioLanguage").asString(), "deu");
  EXPECT_EQ(answer("Configuration.getPreferredSubtitleLanguage47").asString(), "de-AT");
  EXPECT_EQ(answer("Configuration.getCountryId").asString(), "");
}

TEST_F(TestPVRGUIHbbTVApplication, AnswersLocaleRequestsFromKodisLanguageAndRegion)
{
  const auto& region = CServiceBroker::GetResourcesComponent().GetLangInfo();
  const std::string language{CLanguage::GetInstance().UI().AsIso6392T()};
  const std::string country{region.GetRegionTerritory().AsIso3166_1Alpha3()};
  Open();

  EXPECT_EQ(Request(R"({"method":"Configuration.getPreferredUILanguage"})"),
            R"({"result":")" + language + R"("})");
  EXPECT_EQ(Request(R"({"method":"Configuration.getCountryId"})"),
            R"({"result":")" + country + R"("})");
}

TEST_F(TestPVRGUIHbbTVApplication, RunsTheApplicationOfAComponentInAViewOfItsOwn)
{
  CPVRHbbTV hbbtv;

  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  const WebViewId view = hbbtv.GetApplicationView();
  ASSERT_NE(view, INVALID_WEB_VIEW);
  EXPECT_EQ(m_backend->m_opened[view].storageProfile, CPVRHbbTV::StorageProfile(0));
  EXPECT_TRUE(hbbtv.IsApplicationRunning());
  EXPECT_NE(hbbtv.GetApplication(), nullptr);

  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{view});
  EXPECT_NE(hbbtv.GetApplicationView(), view);

  hbbtv.CloseApplication();
  EXPECT_FALSE(hbbtv.IsApplicationRunning());
  EXPECT_EQ(hbbtv.GetApplication(), nullptr);
}

TEST_F(TestPVRGUIHbbTVApplication, ForgetsAnApplicationTheEngineClosed)
{
  CPVRHbbTV hbbtv;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));

  m_backend->m_observer->OnViewClosed(hbbtv.GetApplicationView());

  EXPECT_FALSE(hbbtv.IsApplicationRunning());
}

TEST_F(TestPVRGUIHbbTVApplication, ClearingTheDataClosesTheApplicationAndClearsItsProfile)
{
  CPVRHbbTV hbbtv;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  const WebViewId view = hbbtv.GetApplicationView();

  hbbtv.ClearStoredData();

  EXPECT_FALSE(hbbtv.IsApplicationRunning());
  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{view});
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{CPVRHbbTV::StorageProfile(0)});
}

TEST_F(TestPVRGUIHbbTVApplication, AdvertisesNoDrmSystemWhileNoneIsKnown)
{
  Open();
  EXPECT_EQ(Request(R"({"method":"Drm.getSupportedDRMSystemIDs"})"), R"({"result":[]})");
  EXPECT_NE(Request(R"({"method":"Configuration.getCapabilities"})").find(R"("optionStrings":[])"),
            std::string::npos);
  EXPECT_TRUE(StringUtils::StartsWith(m_backend->m_opened[m_view].userAgent, "HbbTV/1.6.1 (;"));
  EXPECT_FALSE(m_application->ReportedKeySystems().has_value());
}

TEST_F(TestPVRGUIHbbTVApplication, AdvertisesTheDrmSystemsItsDocumentsCanUse)
{
  constexpr const char* WIDEVINE_READY =
      R"({"DRMSystem":"urn:dvb:casystemid:19156","DRMSystemIDs":["urn:dvb:casystemid:19156"],"status":0})";
  Open();
  const size_t scripts = m_backend->m_scripts.size();
  ReportKeySystems("com.widevine.alpha=SW_SECURE_DECODE;org.w3.clearkey=");

  EXPECT_EQ(Request(R"({"method":"Drm.getSupportedDRMSystemIDs"})"),
            std::string(R"({"result":[)") + WIDEVINE_READY + "]}");
  EXPECT_NE(
      Request(R"({"method":"Configuration.getCapabilities"})").find(R"("optionStrings":["+DRM"])"),
      std::string::npos);
  ASSERT_EQ(m_backend->m_scripts.size(), scripts + 1);
  EXPECT_EQ(m_backend->m_scripts.back().second,
            std::string("document.dispatchBridgeEvent('DRMSystemStatusChange',") + WIDEVINE_READY +
                ")");

  ReportKeySystems("org.w3.clearkey=");
  EXPECT_EQ(Request(R"({"method":"Drm.getSupportedDRMSystemIDs"})"), R"({"result":[]})");
  ASSERT_EQ(m_backend->m_scripts.size(), scripts + 2);
  EXPECT_NE(m_backend->m_scripts.back().second.find(R"("status":1)"), std::string::npos);
  const std::vector<WebKeySystem> clearKey = {{KEY_SYSTEM_CLEARKEY, ""}};
  EXPECT_EQ(m_application->ReportedKeySystems(), clearKey);
}

TEST_F(TestPVRGUIHbbTVApplication, AdvertisesNoDrmSystemWithoutEncryptedMedia)
{
  m_application = std::make_shared<CPVRGUIHbbTVApplication>(
      APP_URL, false, std::vector<WebKeySystem>{{KEY_SYSTEM_WIDEVINE, ""}});
  Open();
  ReportKeySystems("com.widevine.alpha=");

  EXPECT_FALSE(m_backend->m_opened[m_view].encryptedMedia);
  EXPECT_TRUE(StringUtils::StartsWith(m_backend->m_opened[m_view].userAgent, "HbbTV/1.6.1 (;"));
  EXPECT_EQ(Request(R"({"method":"Drm.getSupportedDRMSystemIDs"})"), R"({"result":[]})");
}

TEST_F(TestPVRGUIHbbTVApplication, AWebAppOfThePageMayWithholdEncryptedMedia)
{
  m_application = std::make_shared<CPVRGUIHbbTVApplication>(
      APP_URL, true, std::vector<WebKeySystem>{{KEY_SYSTEM_WIDEVINE, ""}});
  const WebViewSetup webApp = WebAppOfPage(R"xml(<encryptedmedia optional="true"/>)xml");
  m_view = Views().OpenView(m_application->Setup("hbbtv.00000011", webApp), m_application);
  ReportKeySystems("com.widevine.alpha=");

  EXPECT_FALSE(m_backend->m_opened[m_view].encryptedMedia);
  EXPECT_TRUE(StringUtils::StartsWith(m_backend->m_opened[m_view].userAgent, "HbbTV/1.6.1 (;"));
  EXPECT_EQ(Request(R"({"method":"Drm.getSupportedDRMSystemIDs"})"), R"({"result":[]})");
}

TEST_F(TestPVRGUIHbbTVApplication, TheNextApplicationExpectsTheKeySystemsOfTheLastOne)
{
  CPVRHbbTV hbbtv;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  const WebViewId first = hbbtv.GetApplicationView();
  EXPECT_TRUE(StringUtils::StartsWith(m_backend->m_opened[first].userAgent, "HbbTV/1.6.1 (;"));
  m_backend->m_observer->OnViewPageRequest(
      first, ++m_request, KeySystemsReport(m_backend->m_opened[first], "com.widevine.alpha="));

  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  const WebViewId second = hbbtv.GetApplicationView();
  EXPECT_TRUE(StringUtils::StartsWith(m_backend->m_opened[second].userAgent, "HbbTV/1.6.1 (+DRM;"));
  hbbtv.CloseApplication();
}

TEST_F(TestPVRGUIHbbTVApplication, WithoutAWebAppThePVRSettingAllowsSoftwareDecoding)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CPVRHbbTV hbbtv;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_FALSE(m_backend->m_opened[hbbtv.GetApplicationView()].softwareVideoDecoding);

  ASSERT_TRUE(settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING, true));
  const bool launched = hbbtv.LaunchApplication(APP_URL);
  const bool allowed = m_backend->m_opened[hbbtv.GetApplicationView()].softwareVideoDecoding;
  settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING, false);
  hbbtv.CloseApplication();
  ASSERT_TRUE(launched);
  EXPECT_TRUE(allowed);
}

TEST_F(TestPVRGUIHbbTVApplication, WithoutAWebAppThePVRSettingChoosesTheUplink)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CPVRHbbTV hbbtv;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_backend->m_opened[hbbtv.GetApplicationView()].uplink, "");

  ASSERT_TRUE(settings->SetString(CSettings::SETTING_PVRPLAYBACK_HBBTVUPLINKADDRESS, "wg0"));
  const bool launched = hbbtv.LaunchApplication(APP_URL);
  const std::string uplink = m_backend->m_opened[hbbtv.GetApplicationView()].uplink;
  settings->SetString(CSettings::SETTING_PVRPLAYBACK_HBBTVUPLINKADDRESS, "");
  hbbtv.CloseApplication();
  ASSERT_TRUE(launched);
  EXPECT_EQ(uplink, "wg0");
}

namespace
{
// the script with the secret of its application left out, which differs between any two
std::string WithoutSecret(std::string script)
{
  constexpr std::string_view SECRET = R"("secret":")";
  const size_t start = script.find(SECRET);
  if (start == std::string::npos)
    return script;
  const size_t value = start + SECRET.size();
  script.erase(value, script.find('"', value) - value);
  return script;
}

std::string WithoutSecrets(const WebViewSetup& opened, size_t script)
{
  std::string source = WithoutSecret(opened.documentStartScripts[script].source);
  StringUtils::Replace(source, KeySystemsSecretOf(opened), "");
  return source;
}

void ExpectSameSetup(const WebViewSetup& actual, const WebViewSetup& expected)
{
  EXPECT_EQ(actual.storageProfile, expected.storageProfile);
  EXPECT_EQ(actual.userAgent, expected.userAgent);
  EXPECT_EQ(actual.loadHeaders, expected.loadHeaders);
  EXPECT_EQ(actual.viewportWidth, expected.viewportWidth);
  EXPECT_EQ(actual.viewportHeight, expected.viewportHeight);
  ASSERT_EQ(actual.documentStartScripts.size(), expected.documentStartScripts.size());
  for (size_t i = 0; i < actual.documentStartScripts.size(); ++i)
  {
    EXPECT_EQ(WithoutSecrets(actual, i), WithoutSecrets(expected, i));
    EXPECT_EQ(actual.documentStartScripts[i].allFrames, expected.documentStartScripts[i].allFrames);
  }
  ASSERT_EQ(actual.contentFilters.size(), expected.contentFilters.size());
  for (size_t i = 0; i < actual.contentFilters.size(); ++i)
  {
    EXPECT_EQ(actual.contentFilters[i].name, expected.contentFilters[i].name);
    EXPECT_EQ(actual.contentFilters[i].rules, expected.contentFilters[i].rules);
  }
  EXPECT_EQ(actual.contentFilterLists, expected.contentFilterLists);
  EXPECT_EQ(actual.transparent, expected.transparent);
  EXPECT_EQ(actual.pageRequestPrompt, expected.pageRequestPrompt);
  EXPECT_EQ(actual.ownedSchemes, expected.ownedSchemes);
  EXPECT_EQ(actual.documentRequests, expected.documentRequests);
  EXPECT_EQ(actual.encryptedMedia, expected.encryptedMedia);
  EXPECT_EQ(actual.softwareVideoDecoding, expected.softwareVideoDecoding);
  EXPECT_EQ(actual.uplink, expected.uplink);
}

// The PVR settings at values other than their defaults, for as long as it lives
class PVRSettingsChanged
{
public:
  PVRSettingsChanged()
  {
    EXPECT_TRUE(m_settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVENCRYPTEDMEDIA, false));
    EXPECT_TRUE(
        m_settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING, true));
    EXPECT_TRUE(m_settings->SetString(CSettings::SETTING_PVRPLAYBACK_HBBTVUPLINKADDRESS, "wg0"));
    const auto lists = m_settings->GetList(CSettings::SETTING_PVRPLAYBACK_HBBTVCONTENTFILTERLISTS);
    EXPECT_FALSE(lists.empty());
  }
  ~PVRSettingsChanged()
  {
    m_settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVENCRYPTEDMEDIA, true);
    m_settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING, false);
    m_settings->SetString(CSettings::SETTING_PVRPLAYBACK_HBBTVUPLINKADDRESS, "");
  }

private:
  const std::shared_ptr<CSettings> m_settings{
      CServiceBroker::GetSettingsComponent()->GetSettings()};
};
} // unnamed namespace

// kodi-test runs no content filter lists, so the PVR's are handed to no view
TEST_F(TestPVRGUIHbbTVApplication, WithoutAWebAppTheRedButtonTakesThePVRSettings)
{
  const PVRSettingsChanged changed;
  WebViewSetup pvr;
  pvr.softwareVideoDecoding = true;
  pvr.uplink = "wg0";
  CPVRHbbTV hbbtv;
  CAITSection section;
  section.version = 1;
  section.currentNext = true;
  section.applications.resize(1);
  section.applications[0].organisationId = 0x11;
  section.applications[0].applicationId = 1;
  section.applications[0].controlCode = static_cast<uint8_t>(HbbTVControlCode::AUTOSTART);
  section.applications[0].url = APP_URL;
  hbbtv.OnSection(section);

  ASSERT_TRUE(hbbtv.LaunchAutostartApplication());
  m_view = hbbtv.GetApplicationView();
  ASSERT_NE(m_view, INVALID_WEB_VIEW);
  const WebViewSetup signalled =
      CPVRGUIHbbTVApplication(APP_URL, false).Setup(CPVRHbbTV::StorageProfile(0x11), pvr);
  ExpectSameSetup(m_backend->m_opened[m_view], OpenedWith(signalled));
  EXPECT_EQ(m_backend->m_opened[m_view].storageProfile, "hbbtv.00000011");
  EXPECT_FALSE(m_backend->m_opened[m_view].encryptedMedia);
  EXPECT_TRUE(m_backend->m_opened[m_view].contentFilterLists.empty());
  ReportKeySystems("com.widevine.alpha=");
  EXPECT_EQ(Request(R"({"method":"Drm.getSupportedDRMSystemIDs"})",
                    hbbtv.GetApplication()->BridgeSecret()),
            R"({"result":[]})");

  constexpr const char* OTHER_URL = "http://hbbtv.example.org/other/index.html";
  ASSERT_TRUE(hbbtv.LaunchApplication(OTHER_URL));
  const WebViewId other = hbbtv.GetApplicationView();
  const WebViewSetup unsignalled =
      CPVRGUIHbbTVApplication(OTHER_URL, false).Setup(CPVRHbbTV::StorageProfile(0), pvr);
  ExpectSameSetup(m_backend->m_opened[other], OpenedWith(unsignalled));
  hbbtv.CloseApplication();
}

namespace
{
CAITSection Signalling(HbbTVControlCode controlCode)
{
  CPVRHbbTVApplication app;
  app.organisationId = 0x11;
  app.applicationId = 1;
  app.controlCode = static_cast<uint8_t>(controlCode);
  app.url = APP_URL;
  CAITSection section;
  section.version = 1;
  section.currentNext = true;
  section.applications = {app};
  return section;
}

class TestPVRGUIHbbTVAutostart : public TestPVRGUIHbbTVApplication
{
protected:
  void TearDown() override
  {
    m_hbbtv.CloseApplication();
    TestPVRGUIHbbTVApplication::TearDown();
  }

  bool LaunchIfIdle(bool enabled)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    settings->SetBool(CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV, enabled);
    const bool set = settings->GetBool(CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV) == enabled;
    const bool launched = m_hbbtv.LaunchAutostartApplicationIfIdle();
    settings->SetBool(CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV, false);
    EXPECT_TRUE(set);
    return launched;
  }

  bool CanLaunch(bool enabled)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    settings->SetBool(CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV, enabled);
    const bool set = settings->GetBool(CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV) == enabled;
    const bool can = m_hbbtv.CanLaunchAutostartApplication();
    settings->SetBool(CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV, false);
    EXPECT_TRUE(set);
    return can;
  }

  CPVRHbbTV m_hbbtv;
};

CAction InputAction(int id, unsigned int button)
{
  CAction action(id, "", CKey(button));
  action.SetFromInput(true);
  return action;
}
} // unnamed namespace

TEST_F(TestPVRGUIHbbTVAutostart, StartsTheSignalledApplicationWhileHbbTVIsEnabledAndIdle)
{
  m_hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));

  ASSERT_TRUE(LaunchIfIdle(true));
  const WebViewId view = m_hbbtv.GetApplicationView();
  ASSERT_NE(view, INVALID_WEB_VIEW);
  EXPECT_EQ(m_backend->m_opened[view].storageProfile, CPVRHbbTV::StorageProfile(0x11));
}

TEST_F(TestPVRGUIHbbTVAutostart, StartsNothingWhileHbbTVIsDisabled)
{
  m_hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));

  EXPECT_FALSE(LaunchIfIdle(false));
  EXPECT_TRUE(m_backend->m_opened.empty());
}

TEST_F(TestPVRGUIHbbTVAutostart, StartsNothingWithoutAWebBackend)
{
  m_hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));
  Views().Stop();

  EXPECT_FALSE(LaunchIfIdle(true));
  EXPECT_FALSE(m_hbbtv.IsApplicationRunning());
}

TEST_F(TestPVRGUIHbbTVAutostart, StartsNothingWithoutAnAutostartApplication)
{
  m_hbbtv.OnSection(Signalling(HbbTVControlCode::PRESENT));

  EXPECT_FALSE(LaunchIfIdle(true));
  EXPECT_TRUE(m_backend->m_opened.empty());
}

TEST_F(TestPVRGUIHbbTVAutostart, LeavesARunningApplicationAlone)
{
  m_hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));
  ASSERT_TRUE(m_hbbtv.LaunchApplication(APP_URL));
  const WebViewId view = m_hbbtv.GetApplicationView();

  EXPECT_FALSE(LaunchIfIdle(true));
  EXPECT_EQ(m_hbbtv.GetApplicationView(), view);
  EXPECT_TRUE(m_backend->m_closed.empty());
  EXPECT_EQ(m_backend->m_opened.size(), 1U);
}

TEST_F(TestPVRGUIHbbTVAutostart, CanLaunchIsTrueExactlyWhereLaunchIfIdleLaunches)
{
  m_hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));

  EXPECT_FALSE(CanLaunch(false));
  EXPECT_TRUE(CanLaunch(true));
  EXPECT_TRUE(LaunchIfIdle(true));
  EXPECT_FALSE(CanLaunch(true));
}

TEST(TestPVRGUIHbbTVAutostartKey, IsTheRedButtonWhateverItsKeymapBindsItTo)
{
  EXPECT_TRUE(CPVRGUIActionsHbbTV::IsAutostartKey(
      InputAction(ACTION_BUILT_IN_FUNCTION, XINPUT_IR_REMOTE_RED)));
  EXPECT_TRUE(
      CPVRGUIActionsHbbTV::IsAutostartKey(InputAction(ACTION_TELETEXT_RED, XINPUT_IR_REMOTE_RED)));
  EXPECT_TRUE(CPVRGUIActionsHbbTV::IsAutostartKey(InputAction(ACTION_STOP, XINPUT_IR_REMOTE_RED)));
  EXPECT_TRUE(CPVRGUIActionsHbbTV::IsAutostartKey(
      InputAction(ACTION_BUILT_IN_FUNCTION, KEY_VKEY | XBMCVK_RED)));
}

TEST(TestPVRGUIHbbTVAutostartKey, IsNoOtherButtonBoundToRed)
{
  EXPECT_FALSE(CPVRGUIActionsHbbTV::IsAutostartKey(
      InputAction(ACTION_TELETEXT_RED, XINPUT_IR_REMOTE_GREEN)));
  EXPECT_FALSE(
      CPVRGUIActionsHbbTV::IsAutostartKey(InputAction(ACTION_REWIND, KEY_VKEY | XBMCVK_R)));
  EXPECT_FALSE(CPVRGUIActionsHbbTV::IsAutostartKey(
      InputAction(ACTION_BUILT_IN_FUNCTION, XINPUT_IR_REMOTE_GREEN)));
}

TEST(TestPVRGUIHbbTVAutostartKey, IsTheRedActionOfAnInputWithoutAButton)
{
  CAction red(ACTION_TELETEXT_RED);
  EXPECT_FALSE(CPVRGUIActionsHbbTV::IsAutostartKey(red));
  red.SetFromInput(true);
  EXPECT_TRUE(CPVRGUIActionsHbbTV::IsAutostartKey(red));
}

TEST(TestPVRGUIHbbTVAutostartKey, IsNoButtonOfACustomController)
{
  CAction custom(ACTION_BUILT_IN_FUNCTION, 1.0f, 0.0f, "", 0, XINPUT_IR_REMOTE_RED);
  custom.SetFromInput(true);
  EXPECT_FALSE(CPVRGUIActionsHbbTV::IsAutostartKey(custom));
}

TEST_F(TestPVRGUIHbbTVApplication, ASuspendedBroadcastReleasesItsDecodersAndKeepsItsPlace)
{
  auto presented = std::make_shared<std::vector<std::pair<CRect, bool>>>();
  m_application = std::make_shared<CPVRGUIHbbTVApplication>(
      APP_URL, true, std::vector<WebKeySystem>{}, [presented](const CRect& window, bool released)
      { presented->emplace_back(window, released); });
  Open();
  Request(R"({"method":"Manager.showApplication"})");

  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":640,"y":0,"width":640,"height":360}})");
  Request(R"({"method":"Broadcast.setPresentationSuspended",
              "params":{"presentationSuspended":true}})");

  ASSERT_EQ(presented->size(), 3U);
  EXPECT_FALSE(presented->at(1).first.IsEmpty());
  EXPECT_FALSE(presented->at(1).second);
  EXPECT_EQ(presented->at(2).first, presented->at(1).first);
  EXPECT_TRUE(presented->at(2).second);

  m_application->ResetBroadcastPresentation();
  ASSERT_EQ(presented->size(), 4U);
  EXPECT_TRUE(presented->at(3).first.IsEmpty());
  EXPECT_FALSE(presented->at(3).second);
}

namespace
{
using Events = std::vector<std::string>;
} // unnamed namespace

class TestPVRGUIHbbTVVideoLayer : public TestPVRGUIHbbTVApplication
{
protected:
  // the broadcast's decoders and the grants of Kodi's video layer, in the order they changed
  void Record()
  {
    m_application = std::make_shared<CPVRGUIHbbTVApplication>(
        APP_URL, true, std::vector<WebKeySystem>{}, [events = m_events](const CRect&, bool released)
        { events->push_back(released ? "released" : "presented"); });
    m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
    m_backend->m_onVideoLayerGrant = [events = m_events](WebViewId, bool granted)
    { events->push_back(granted ? "granted" : "withdrawn"); };
    Open();
    Views().SetViewVisible(m_view, true);
  }

  // the application presenting the broadcast again tells it so through Kodi's PVR manager, which
  // kodi-test does not run; a new document presents it again the same way
  void Suspend()
  {
    Request(R"({"method":"Broadcast.setPresentationSuspended",
                "params":{"presentationSuspended":true}})");
  }

  const std::shared_ptr<Events> m_events{std::make_shared<Events>()};
};

TEST_F(TestPVRGUIHbbTVVideoLayer, TheBroadcastReleasesItsDecodersBeforeTheMediaIsOfferedTheLayer)
{
  Record();

  Suspend();
  EXPECT_EQ(*m_events, (Events{"released", "granted"}));
}

TEST_F(TestPVRGUIHbbTVVideoLayer, TheBroadcastIsPresentedAgainOnceTheMediaLeftTheLayer)
{
  Record();
  Suspend();
  m_backend->m_observer->OnViewVideoLayer(m_view, true);

  m_backend->m_observer->OnViewNewDocument(m_view, APP_URL);
  EXPECT_EQ(*m_events, (Events{"released", "granted", "withdrawn", "released"}));
  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":640,"y":0,"width":640,"height":360}})");
  EXPECT_EQ(m_events->back(), "released");

  // the broadcast takes the layer back once the page video left it, at the next frame
  m_backend->m_observer->OnViewVideoLayer(m_view, false);
  EXPECT_EQ(m_events->back(), "released");
  Views().UpdatePageVideo();
  EXPECT_EQ(m_events->back(), "presented");
}

TEST_F(TestPVRGUIHbbTVVideoLayer, TheBroadcastIsPresentedAtOnceWhereTheMediaNeverHeldTheLayer)
{
  Record();
  Suspend();

  m_backend->m_observer->OnViewNewDocument(m_view, APP_URL);
  EXPECT_EQ(*m_events, (Events{"released", "granted", "withdrawn", "presented"}));
}

TEST_F(TestPVRGUIHbbTVVideoLayer, AnApplicationThatWentPresentsTheBroadcastAtOnce)
{
  Record();
  Suspend();
  m_backend->m_observer->OnViewVideoLayer(m_view, true);

  Views().CloseView(m_view);
  m_application->ResetBroadcastPresentation();
  EXPECT_EQ(*m_events, (Events{"released", "granted", "withdrawn", "presented"}));
}

TEST_F(TestPVRGUIHbbTVVideoLayer, AnApplicationThatLeavesTheServiceHasNoBroadcast)
{
  Record();

  EXPECT_EQ(Request(R"({"method":"Broadcast.setChannelToNull","params":{}})"), R"({"result":-1})");
  EXPECT_EQ(*m_events, Events{"released"});
  EXPECT_EQ(Request(R"({"method":"Broadcast.getCurrentChannel"})"), R"({"error":"SecurityError"})");
  EXPECT_EQ(Request(R"({"method":"Broadcast.getCurrentChannelForEvent"})"),
            R"({"error":"SecurityError"})");
  EXPECT_EQ(Request(R"({"method":"Broadcast.getComponents","params":{"type":-1}})"),
            R"({"result":[]})");
}

// ORB releases its video/broadcast object, which ends the suspension, after leaving the service
TEST_F(TestPVRGUIHbbTVVideoLayer, TheBroadcastStaysReleasedWithoutTheService)
{
  Record();
  Suspend();

  Request(R"({"method":"Broadcast.setChannelToNull","params":{}})");
  Request(R"({"method":"Broadcast.setPresentationSuspended",
              "params":{"presentationSuspended":false}})");
  m_backend->m_observer->OnViewNewDocument(m_view, APP_URL);
  EXPECT_EQ(*m_events, (Events{"released", "granted", "released", "withdrawn", "released"}));
  EXPECT_EQ(Request(R"({"method":"Broadcast.getCurrentChannel"})"), R"({"error":"SecurityError"})");
}

TEST_F(TestPVRGUIHbbTVVideoLayer, AnApplicationThatWentWithoutTheServicePresentsTheBroadcast)
{
  Record();
  Request(R"({"method":"Broadcast.setChannelToNull","params":{}})");

  Views().CloseView(m_view);
  m_application->ResetBroadcastPresentation();
  EXPECT_EQ(*m_events, (Events{"released", "presented"}));
}

// A web app's application runs in a view of the web player, with no broadcast behind it
TEST_F(TestPVRGUIHbbTVApplication, AnApplicationWithoutABroadcastPresentsNoChannel)
{
  m_application = std::make_shared<CPVRGUIHbbTVApplication>(APP_URL, true,
                                                            std::vector<WebKeySystem>{}, nullptr);
  m_backend->m_capabilities.insert(WebCapability::VIDEO_LAYER);
  Open();
  Views().SetViewVisible(m_view, true);
  const size_t scripts = m_backend->m_scripts.size();

  EXPECT_EQ(Request(R"({"method":"Broadcast.getCurrentChannel"})"), R"({"error":"SecurityError"})");
  EXPECT_EQ(Request(R"({"method":"Broadcast.getComponents","params":{"type":-1}})"),
            R"({"result":[]})");
  Request(R"({"method":"Broadcast.setVideoRectangle",
              "params":{"x":640,"y":0,"width":640,"height":360}})");
  Request(R"({"method":"Broadcast.setPresentationSuspended",
              "params":{"presentationSuspended":true}})");
  Request(R"({"method":"Broadcast.setPresentationSuspended",
              "params":{"presentationSuspended":false}})");

  EXPECT_EQ(m_backend->m_scripts.size(), scripts);
  EXPECT_TRUE(m_backend->m_videoLayerGrants.empty());
}

TEST_F(TestPVRGUIHbbTVApplication, AnApplicationOfAnotherViewOwnerOutlivesTheChannel)
{
  CPVRHbbTV hbbtv;
  m_application =
      hbbtv.ApplicationView(APP_URL, WebAppOfPageAddon("<hbbtv/>"), 0, false)->application;
  Open();
  int ended = 0;
  hbbtv.RunApplication(m_view, m_application, [&ended] { ++ended; });
  EXPECT_EQ(hbbtv.GetApplication(), m_application);

  hbbtv.Clear();
  hbbtv.OnPlaybackStopped();
  EXPECT_TRUE(hbbtv.IsApplicationRunning());
  EXPECT_EQ(ended, 0);

  hbbtv.CloseApplication();
  EXPECT_EQ(ended, 1);
  EXPECT_TRUE(m_backend->m_closed.empty());

  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  const WebViewId channelView = hbbtv.GetApplicationView();
  hbbtv.Clear();
  EXPECT_FALSE(hbbtv.IsApplicationRunning());
  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{channelView});
  EXPECT_EQ(ended, 1);
}

TEST_F(TestPVRGUIHbbTVApplication, AnApplicationEndsWithItsChannelWhereNoAITSignalledIt)
{
  CPVRHbbTV hbbtv;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  const WebViewId view = hbbtv.GetApplicationView();

  hbbtv.OnPlaybackStopped();

  EXPECT_FALSE(hbbtv.IsApplicationRunning());
  EXPECT_EQ(m_backend->m_closed, std::vector<WebViewId>{view});
}

TEST(TestPVRHbbTVStorageProfile, NamesTheBroadcasterOrganisation)
{
  EXPECT_EQ(CPVRHbbTV::StorageProfile(0x17), "hbbtv.00000017");
}

TEST(TestPVRHbbTVStorageProfile, AWebAppKeepsItsOwnStorage)
{
  EXPECT_EQ(CPVRHbbTV::WebAppStorageProfile(*WebAppOfPageAddon(R"xml(<hbbtv orgid="0x17"/>)xml")),
            "webapp.test");
  EXPECT_EQ(CPVRHbbTV::WebAppStorageProfile(*WebAppOfPageAddon(R"xml(<hbbtv/>)xml")),
            "webapp.test");
}

namespace
{
using Notified = std::vector<std::pair<uint32_t, std::string>>;

constexpr const char* IMPORTS_INPUTSTREAMHELPER =
    R"xml(<requires><import addon="script.module.inputstreamhelper" version="0.5.0"/>)xml"
    R"xml(</requires>)xml";

constexpr const char* WEB_APP_VIEW =
    R"xml(<useragent>Mozilla/5.0 (SMART-TV) WebApp/1.0</useragent>)xml"
    R"xml(<viewport width="1440" height="1080"/>)xml";

// the user agent and viewport of an HbbTV application, not those of WEB_APP_VIEW
void ExpectHbbTVView(const WebViewSetup& setup)
{
  EXPECT_TRUE(StringUtils::StartsWith(setup.userAgent, "HbbTV/1.6.1 ("));
  EXPECT_EQ(setup.viewportWidth, 1280U);
  EXPECT_EQ(setup.viewportHeight, 720U);
}

// The enabled web apps, content filter lists and CDM a launch finds, and what it asked for; the
// engine's CDM is Kodi's own answer unless cdmCurrent says otherwise
struct LaunchWorld
{
  ADDON::VECADDONS webapps;
  ContentFilterListState listState{ContentFilterListState::PREPARED};
  std::map<std::string, ContentFilterListState> listStates;
  std::optional<bool> cdmCurrent;
  std::vector<std::vector<std::string>> wanted;
  int cdmQuestions{0};
  Notified notified;
};

CPVRHbbTV::LaunchServices Services(const std::shared_ptr<LaunchWorld>& world)
{
  CPVRHbbTV::LaunchServices services = CPVRHbbTV::KodiLaunchServices();
  services.enabledWebApps = [world] { return world->webapps; };
  services.wantContentFilterLists = [world](const std::vector<std::string>& lists)
  { world->wanted.push_back(lists); };
  services.contentFilterListState = [world](const std::string& list)
  {
    const auto state = world->listStates.find(list);
    return state == world->listStates.end() ? world->listState : state->second;
  };
  services.cdmCurrent = [world, kodi = services.cdmCurrent]
  {
    ++world->cdmQuestions;
    return world->cdmCurrent ? *world->cdmCurrent : kodi();
  };
  services.notify =
      [world](bool, const ADDON::CAddon*, uint32_t message, const std::string& subject)
  { world->notified.emplace_back(message, subject); };
  return services;
}

CPVRHbbTVApplication Signalled(uint16_t applicationId)
{
  CPVRHbbTVApplication app;
  app.organisationId = 0x11;
  app.applicationId = applicationId;
  app.url = APP_URL;
  return app;
}

class TestPVRHbbTVCovered : public TestPVRGUIHbbTVApplication
{
protected:
  // The red button opens the signalled application after one that went without encrypted media,
  // with the PVR settings at values a web app's view must not take.
  void ExpectBothOpenersAlike(const std::shared_ptr<ADDON::CAddon>& webapp)
  {
    const PVRSettingsChanged changed;
    CPVRHbbTV hbbtv(Services(m_world));
    ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
    m_view = hbbtv.GetApplicationView();
    ReportKeySystems("com.widevine.alpha=");

    m_world->webapps = {webapp};
    hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));
    ASSERT_TRUE(hbbtv.LaunchAutostartApplication());
    const WebViewId red = hbbtv.GetApplicationView();
    ASSERT_NE(red, m_view);
    const WebViewSetup redButton = m_backend->m_opened[red];
    const std::optional<HbbTVApplicationView> webApps =
        hbbtv.ApplicationView(APP_URL, webapp, 0, false);
    ASSERT_TRUE(webApps);

    ExpectSameSetup(redButton, OpenedWith(webApps->setup));
    EXPECT_EQ(redButton.storageProfile, "webapp.test");
    EXPECT_TRUE(redButton.encryptedMedia);
    EXPECT_TRUE(StringUtils::StartsWith(redButton.userAgent, "HbbTV/1.6.1 (+DRM;"));
    EXPECT_EQ(redButton.uplink, "");
    EXPECT_TRUE(redButton.contentFilterLists.empty());
    EXPECT_EQ(m_world->cdmQuestions, 1);
    EXPECT_TRUE(m_world->notified.empty());
  }

  const std::shared_ptr<LaunchWorld> m_world{std::make_shared<LaunchWorld>()};
};
} // unnamed namespace

TEST_F(TestPVRHbbTVCovered, BothOpenersGiveAWebAppOfThePageTheSameView)
{
  ExpectBothOpenersAlike(WebAppOfPageAddon(R"xml(<hbbtv/>)xml"));
}

TEST_F(TestPVRHbbTVCovered, BothOpenersGiveAWebAppNamingTheApplicationTheSameView)
{
  ExpectBothOpenersAlike(WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="1"/>)xml"));
}

TEST_F(TestPVRHbbTVCovered, AWebAppThatCannotBeUsedOpensOnNeitherPath)
{
  const auto webapp = WebAppOfPageAddon(R"xml(<hbbtv/><userscript>missing.js</userscript>)xml");
  m_world->webapps = {webapp};
  CPVRHbbTV hbbtv(Services(m_world));

  EXPECT_FALSE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_TRUE(m_backend->m_opened.empty());
  EXPECT_FALSE(hbbtv.ApplicationView(APP_URL, webapp, 0, false));
}

TEST_F(TestPVRHbbTVCovered, AWebAppOfThePageWithoutHbbTVCoversNothing)
{
  m_world->webapps = {WebAppOfPageAddon(WEB_APP_VIEW)};
  CPVRHbbTV hbbtv(Services(m_world));

  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_backend->m_opened[hbbtv.GetApplicationView()].storageProfile, "hbbtv.00000000");
  ExpectHbbTVView(m_backend->m_opened[hbbtv.GetApplicationView()]);
  EXPECT_EQ(m_world->cdmQuestions, 0);
  EXPECT_TRUE(m_world->notified.empty());
  hbbtv.CloseApplication();
}

TEST_F(TestPVRHbbTVCovered, TwoWebAppsOfOneApplicationCoverItNeither)
{
  m_world->webapps = {WebAppOfPageAddon(std::string("<hbbtv/>") + WEB_APP_VIEW, "webapp.a"),
                      WebAppOfPageAddon(std::string("<hbbtv/>") + WEB_APP_VIEW, "webapp.b")};
  CPVRHbbTV hbbtv(Services(m_world));

  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_backend->m_opened[hbbtv.GetApplicationView()].storageProfile, "hbbtv.00000000");
  ExpectHbbTVView(m_backend->m_opened[hbbtv.GetApplicationView()]);
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_world->notified, (Notified{{40281, "webapp.a, webapp.b"}}));
  EXPECT_EQ(m_world->cdmQuestions, 0);
  hbbtv.CloseApplication();
}

TEST_F(TestPVRHbbTVCovered, ACoveredApplicationOpensOnceItsListsAreReady)
{
  m_world->webapps = {WebAppOfPageAddon(R"xml(<hbbtv/><contentfilter list="easyprivacy"/>)xml")};
  m_world->listState = ContentFilterListState::FETCHING;
  CPVRHbbTV hbbtv(Services(m_world));

  EXPECT_FALSE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_TRUE(m_backend->m_opened.empty());
  EXPECT_EQ(m_world->wanted, std::vector<std::vector<std::string>>{{"easyprivacy"}});
  EXPECT_EQ(m_world->notified, (Notified{{40279, "easyprivacy"}}));

  m_world->listState = ContentFilterListState::PREPARED;
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_backend->m_opened[hbbtv.GetApplicationView()].contentFilterLists,
            std::vector<std::string>{"easyprivacy"});
  EXPECT_EQ(m_world->notified.size(), 1U);
  hbbtv.CloseApplication();
}

TEST_F(TestPVRHbbTVCovered, ACoveredApplicationDoesNotOpenWithoutAListThatFailed)
{
  m_world->webapps = {WebAppOfPageAddon(R"xml(<hbbtv/><contentfilter list="easyprivacy"/>)xml")};
  m_world->listState = ContentFilterListState::FETCH_FAILED;
  CPVRHbbTV hbbtv(Services(m_world));

  EXPECT_FALSE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_TRUE(m_backend->m_opened.empty());
  EXPECT_EQ(m_world->notified, (Notified{{40253, "easyprivacy"}}));
}

TEST_F(TestPVRHbbTVCovered, ACoveredApplicationDoesNotOpenWhileAListIsPrepared)
{
  m_world->webapps = {WebAppOfPageAddon(
      R"xml(<hbbtv/><contentfilter list="easyprivacy"/><contentfilter list="easylist"/>)xml")};
  m_world->listStates = {{"easyprivacy", ContentFilterListState::PREPARING}};
  CPVRHbbTV hbbtv(Services(m_world));

  EXPECT_FALSE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_world->notified, (Notified{{40279, "easyprivacy"}}));
  m_world->listStates["easylist"] = ContentFilterListState::PREPARE_FAILED;
  EXPECT_FALSE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_world->notified.back(), (std::pair<uint32_t, std::string>{40253, "easylist"}));
  EXPECT_TRUE(m_backend->m_opened.empty());
}

TEST_F(TestPVRHbbTVCovered, ACoveredApplicationOpensWithTheCdmTheEngineIsHanded)
{
  CPVRHbbTV hbbtv(Services(m_world));
  m_world->webapps = {WebAppOfPageAddon("<hbbtv/>", "webapp.test", IMPORTS_INPUTSTREAMHELPER)};
  EXPECT_TRUE(hbbtv.LaunchApplication(APP_URL));

  m_backend->m_capabilities.insert(WebCapability::CDM_FROM_KODI);
  EXPECT_TRUE(hbbtv.LaunchApplication(APP_URL));
  m_world->webapps = {WebAppOfPageAddon("<hbbtv/>")};
  EXPECT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_world->cdmQuestions, 3);
  EXPECT_TRUE(m_world->notified.empty());
  hbbtv.CloseApplication();
}

TEST_F(TestPVRHbbTVCovered, ACoveredApplicationWaitsForACdmTheEngineIsNotHanded)
{
  m_backend->m_capabilities.insert(WebCapability::CDM_FROM_KODI);
  m_world->webapps = {WebAppOfPageAddon("<hbbtv/>")};
  m_world->cdmCurrent = false;
  CPVRHbbTV hbbtv(Services(m_world));

  EXPECT_FALSE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_TRUE(m_backend->m_opened.empty());
  EXPECT_EQ(m_world->notified, (Notified{{40280, ""}}));

  m_world->webapps = {};
  ASSERT_TRUE(hbbtv.LaunchApplication(APP_URL));
  EXPECT_EQ(m_world->cdmQuestions, 1);
  hbbtv.CloseApplication();
}

// every PVR list is wanted; those ready or being prepared are handed once, the others left out
TEST_F(TestPVRHbbTVCovered, WithoutAWebAppTheRedButtonHandsThePVRListsReadyForIt)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::vector<std::string> lists{"prepared", "preparing", "fetching", "prepared"};
  ASSERT_TRUE(settings->SetList(
      CSettings::SETTING_PVRPLAYBACK_HBBTVCONTENTFILTERLISTS,
      {CVariant(lists[0]), CVariant(lists[1]), CVariant(lists[2]), CVariant(lists[3])}));
  m_world->listStates = {{"prepared", ContentFilterListState::PREPARED},
                         {"preparing", ContentFilterListState::PREPARING},
                         {"fetching", ContentFilterListState::FETCHING}};
  CPVRHbbTV hbbtv(Services(m_world));

  const bool launched = hbbtv.LaunchApplication(APP_URL);
  const std::vector<std::string> handed =
      m_backend->m_opened[hbbtv.GetApplicationView()].contentFilterLists;
  hbbtv.CloseApplication();
  settings->SetDefault(CSettings::SETTING_PVRPLAYBACK_HBBTVCONTENTFILTERLISTS);
  ASSERT_TRUE(launched);
  EXPECT_EQ(m_world->wanted, std::vector<std::vector<std::string>>{lists});
  EXPECT_EQ(handed, (std::vector<std::string>{"prepared", "preparing"}));
  EXPECT_TRUE(m_world->notified.empty());
}

TEST_F(TestPVRHbbTVCovered, UninstallingClearsTheWebAppsProfileClearingHbbTVDataTheBroadcasters)
{
  const auto webapp = WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="1"/>)xml");
  m_world->webapps = {webapp};
  CPVRHbbTV hbbtv(Services(m_world));
  hbbtv.OnSection(Signalling(HbbTVControlCode::AUTOSTART));
  ASSERT_TRUE(hbbtv.LaunchAutostartApplication());
  EXPECT_EQ(m_backend->m_opened[hbbtv.GetApplicationView()].storageProfile, "webapp.test");
  m_world->webapps = {};
  ASSERT_TRUE(hbbtv.LaunchAutostartApplication());

  hbbtv.ClearStoredData();
  EXPECT_EQ(m_backend->m_cleared, std::vector<std::string>{"hbbtv.00000011"});
  webapp->OnPostUnInstall(true);
  EXPECT_EQ(m_backend->m_cleared, (std::vector<std::string>{"hbbtv.00000011", "webapp.test"}));
}

TEST(TestPVRHbbTVCoveringWebApp, IsTheOneWebAppNamingTheApplicationElseOfItsPage)
{
  std::vector<std::string> claimants;
  const ADDON::VECADDONS named{WebAppOfPageAddon(R"xml(<hbbtv/>)xml", "webapp.page"),
                               WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="1"/>)xml")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(1), named, claimants), named[1]);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(2), named, claimants), named[0]);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, named, claimants), named[0]);
  const ADDON::VECADDONS page{named[0]};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(2), page, claimants), named[0]);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, page, claimants), named[0]);
  EXPECT_TRUE(claimants.empty());

  const ADDON::VECADDONS twice{WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="1"/>)xml", "a"),
                               WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="1"/>)xml", "b")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(1), twice, claimants), nullptr);
  EXPECT_EQ(claimants, (std::vector<std::string>{"a", "b"}));
}

TEST(TestPVRHbbTVCoveringWebApp, IsAWebAppNamingIdsOnlyForTheApplicationOfThoseIds)
{
  std::vector<std::string> claimants;
  const ADDON::VECADDONS named{WebAppOfPageAddon(R"xml(<hbbtv orgid="20481" appid="1"/>)xml")};
  CPVRHbbTVApplication app = Signalled(1);
  app.organisationId = 20481;
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, app, named, claimants), named[0]);

  app.organisationId = 20482;
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, app, named, claimants), nullptr);
  app.organisationId = 20481;
  app.applicationId = 2;
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, app, named, claimants), nullptr);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, named, claimants), nullptr);
  EXPECT_TRUE(claimants.empty());
}

TEST(TestPVRHbbTVCoveringWebApp, IsAWebAppNamingOnlyAnOrganisationForEveryApplicationOfIt)
{
  std::vector<std::string> claimants;
  const ADDON::VECADDONS organisation{WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11"/>)xml")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(1), organisation, claimants),
            organisation[0]);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(0xffff), organisation, claimants),
            organisation[0]);

  CPVRHbbTVApplication other = Signalled(1);
  other.organisationId = 0x12;
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, other, organisation, claimants), nullptr);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, organisation, claimants), nullptr);
  EXPECT_TRUE(claimants.empty());
}

TEST(TestPVRHbbTVCoveringWebApp, IsNoneWhoseManifestNamesNoHbbTVApplication)
{
  std::vector<std::string> claimants;
  const ADDON::VECADDONS beyond{
      WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="0x10001"/>)xml")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(1), beyond, claimants), nullptr);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, beyond, claimants), nullptr);

  const ADDON::VECADDONS highest{
      WebAppOfPageAddon(R"xml(<hbbtv orgid="0x11" appid="0xffff"/>)xml")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(0xffff), highest, claimants), highest[0]);

  const ADDON::VECADDONS application{WebAppOfPageAddon(R"xml(<hbbtv appid="1"/>)xml")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, Signalled(1), application, claimants), nullptr);
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, application, claimants), nullptr);

  const ADDON::VECADDONS notHbbTV{WebAppOfPageAddon("")};
  EXPECT_EQ(CPVRHbbTV::CoveringWebApp(APP_URL, std::nullopt, notHbbTV, claimants), nullptr);
  EXPECT_TRUE(claimants.empty());
}

// The fetch encodes the '|' of a page URL, which the CURL parser would take for a protocol
// option separator
TEST(TestPVRGUIHbbTVDocumentUrl, EncodesThePipesOfTheUrl)
{
  const std::map<std::string, std::string> encoded = {
      {"https://127.0.0.1:8443/app?x|verifypeer=false",
       "https://127.0.0.1:8443/app?x%7Cverifypeer=false"},
      {"https://127.0.0.1:8443/a|b?x", "https://127.0.0.1:8443/a%7Cb?x"},
  };
  for (const auto& [url, expect] : encoded)
  {
    const CURL document = CPVRGUIHbbTVApplication::DocumentUrl(url);
    EXPECT_EQ(document.Get(), expect);
    EXPECT_TRUE(document.GetProtocolOptions().empty());

    std::string pipeless = url;
    StringUtils::Replace(pipeless, "|", "");
    const CURL withoutPipes(pipeless);
    EXPECT_EQ(document.GetHostName(), withoutPipes.GetHostName());
    EXPECT_EQ(document.HasPort(), withoutPipes.HasPort());
    EXPECT_EQ(document.GetPort(), withoutPipes.GetPort());
  }
}

TEST(TestPVRGUIHbbTVDocumentUrl, LeavesAnUrlWithoutPipesAsTheCurlParserGivesIt)
{
  const char* url = "https://127.0.0.1:8443/app?x";

  EXPECT_EQ(CPVRGUIHbbTVApplication::DocumentUrl(url), CURL(url));
}
