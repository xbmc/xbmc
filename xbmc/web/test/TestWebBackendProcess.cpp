/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebBackendProcess.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebEngineTransport.h"

#if defined(TARGET_LINUX) && defined(HAS_WEB_BACKEND)
#include "web/wayland/WebEngineTransportWayland.h"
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
}

TEST(TestWebBackendProcess, ShowsAViewShownBeforeItsSurfaceIsBound)
{
  auto transport = std::make_shared<CFakeWebEngineTransport>();
  CWebBackendProcess backend(transport, [] { return WebEngineProgram{"engine"}; });

  backend.OpenView(1, WebViewSetup());
  backend.SetViewVisible(1, std::make_shared<CFakePageLayer>());
  EXPECT_TRUE(transport->m_shownBuffers.empty());

  transport->ViewBound(1);
  EXPECT_EQ(transport->m_shownBuffers, (std::vector<WebViewId>{1}));

  backend.OpenView(2, WebViewSetup());
  transport->ViewBound(2);
  EXPECT_EQ(transport->m_shownBuffers, (std::vector<WebViewId>{1}));
}

TEST(TestWebBackendProcess, FakeTransportRecordsNeutralInput)
{
  CFakeWebEngineTransport transport;
  const WebInputKey key{XBMCK_LEFT, 0, static_cast<XBMCMod>(XBMCKMOD_CTRL), "ArrowLeft", 105};
  transport.SendKey(key, true);

  ASSERT_EQ(transport.m_keys.size(), 1U);
  EXPECT_EQ(transport.m_keys.front().first.sym, XBMCK_LEFT);
  EXPECT_EQ(transport.m_keys.front().first.unicode, 0U);
  EXPECT_EQ(transport.m_keys.front().first.modifiers, static_cast<XBMCMod>(XBMCKMOD_CTRL));
  EXPECT_EQ(transport.m_keys.front().first.code, "ArrowLeft");
  EXPECT_EQ(transport.m_keys.front().first.nativeScancode, 105U);
}

#if defined(TARGET_LINUX) && defined(HAS_WEB_BACKEND)
TEST(TestWebBackendProcess, MapsNeutralInputToEvdev)
{
  EXPECT_EQ(CWebEngineTransportWayland::EvdevKeyCode({XBMCK_UNKNOWN, 0, XBMCKMOD_NONE, {}, 30}),
            30U);
  EXPECT_FALSE(CWebEngineTransportWayland::EvdevKeyCode({}).has_value());
}
#endif
