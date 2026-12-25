/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebBackendProcess.h"
#include "web/WebRemoteKeys.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebEngineTransport.h"

#if defined(TARGET_LINUX) && defined(HAS_WEB_BACKEND)
#include "web/wayland/WebEngineTransportWayland.h"

#include <linux/input-event-codes.h>
#endif

#include <gtest/gtest.h>

using namespace KODI::WEB;

TEST(TestWebBackendProcess, ReportsTransportPageSourceAndPortableCapabilities)
{
  auto transport = std::make_shared<CFakeWebEngineTransport>();
  transport->m_pageSource.buffers = {KODI::WINDOWING::PageBufferKind::CPU};
  CWebBackendProcess backend(transport);

  EXPECT_EQ(backend.GetPageSource().buffers,
            std::vector<KODI::WINDOWING::PageBufferKind>{KODI::WINDOWING::PageBufferKind::CPU});
  EXPECT_TRUE(backend.HasCapability(WebCapability::STORAGE_PROFILES));
  EXPECT_TRUE(backend.HasCapability(WebCapability::INPUT_FROM_KODI));
  EXPECT_FALSE(backend.HasCapability(WebCapability::CDM_FROM_KODI));
}

TEST(TestWebBackendProcess, FakeTransportRecordsNeutralInput)
{
  CFakeWebEngineTransport transport;
  const WebInputKey key{XBMCK_LEFT, 0, static_cast<XBMCMod>(XBMCKMOD_CTRL), "ArrowLeft", 105};
  transport.SendKey(key, true);
  transport.PointerButton(WebPointerButton::BACK, false);
  transport.TouchPoint({7, 11, 13}, WebTouchAction::MOTION);

  ASSERT_EQ(transport.m_keys.size(), 1U);
  EXPECT_EQ(transport.m_keys.front().first.sym, XBMCK_LEFT);
  EXPECT_EQ(transport.m_keys.front().first.unicode, 0U);
  EXPECT_EQ(transport.m_keys.front().first.modifiers, static_cast<XBMCMod>(XBMCKMOD_CTRL));
  EXPECT_EQ(transport.m_keys.front().first.code, "ArrowLeft");
  EXPECT_EQ(transport.m_keys.front().first.nativeScancode, 105U);
  ASSERT_EQ(transport.m_pointerButtons.size(), 1U);
  EXPECT_EQ(transport.m_pointerButtons.front(), std::make_pair(WebPointerButton::BACK, false));
  ASSERT_EQ(transport.m_touchPoints.size(), 1U);
  EXPECT_EQ(transport.m_touchPoints.front().first.id, 7);
  EXPECT_EQ(transport.m_touchPoints.front().first.x, 11);
  EXPECT_EQ(transport.m_touchPoints.front().first.y, 13);
  EXPECT_EQ(transport.m_touchPoints.front().second, WebTouchAction::MOTION);
}

TEST(TestWebBackendProcess, ShowsAViewShownBeforeItsSurfaceIsBound)
{
  auto transport = std::make_shared<CFakeWebEngineTransport>();
  CWebBackendProcess backend(transport,
                             [] { return WebEngineProgram{"engine", "webengine.test", "1.0"}; });

  backend.OpenView(1, WebViewSetup());
  backend.SetViewVisible(1, std::make_shared<CFakePageLayer>());
  EXPECT_TRUE(transport->m_shownBuffers.empty());

  transport->ViewBound(1);
  EXPECT_EQ(transport->m_shownBuffers, (std::vector<WebViewId>{1}));

  backend.OpenView(2, WebViewSetup());
  transport->ViewBound(2);
  EXPECT_EQ(transport->m_shownBuffers, (std::vector<WebViewId>{1}));
}

#if defined(TARGET_LINUX) && defined(HAS_WEB_BACKEND)
TEST(TestWebBackendProcess, MapsNeutralInputToEvdev)
{
  EXPECT_EQ(CWebEngineTransportWayland::EvdevKeyCode({XBMCK_UNKNOWN, 0, XBMCKMOD_NONE, {}, 30}),
            30U);
  EXPECT_EQ(
      CWebEngineTransportWayland::EvdevKeyCode({XBMCK_LEFT, 0, XBMCKMOD_NONE, "ArrowLeft", 0}),
      KEY_LEFT);
  EXPECT_FALSE(CWebEngineTransportWayland::EvdevKeyCode({}).has_value());

  for (int value = static_cast<int>(WebRemoteKey::LEFT);
       value <= static_cast<int>(WebRemoteKey::INFO); ++value)
  {
    const WebRemoteKey remoteKey = static_cast<WebRemoteKey>(value);
    const WebKey webKey = WebKeyFor(remoteKey);
    EXPECT_EQ(CWebEngineTransportWayland::EvdevKeyCode(
                  {webKey.keysym.sym, webKey.keysym.unicode, webKey.keysym.mod,
                   std::string(WebRemoteKeyDomCode(remoteKey)), 0}),
              WebRemoteKeyInputCode(remoteKey))
        << "key " << value;
  }

  const std::vector<std::pair<WebPointerButton, uint32_t>> buttons = {
      {WebPointerButton::PRIMARY, BTN_LEFT},    {WebPointerButton::AUXILIARY, BTN_MIDDLE},
      {WebPointerButton::SECONDARY, BTN_RIGHT}, {WebPointerButton::BACK, BTN_SIDE},
      {WebPointerButton::FORWARD, BTN_EXTRA},
  };
  for (const auto& [button, code] : buttons)
    EXPECT_EQ(CWebEngineTransportWayland::EvdevButtonCode(button), code);
  EXPECT_FALSE(CWebEngineTransportWayland::EvdevButtonCode(static_cast<WebPointerButton>(5)));
}
#endif
