/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/guiinfo/PlayerGUIInfo.h"
#include "web/IWebViewOwner.h"
#include "web/WebViewManager.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebBackend.h"

#include <memory>

#include <gtest/gtest.h>

using namespace KODI::GUILIB::GUIINFO;
using namespace KODI::WEB;

TEST(TestPlayerGUIInfo, AnswersNoWebVideoWhileNoWebPlayerPlays)
{
  CGUIInfoManager infoManager;
  const int webVideo = infoManager.TranslateString("Player.HasWebVideo");
  EXPECT_EQ(webVideo, PLAYER_HAS_WEB_VIDEO);

  CPlayerGUIInfo playerInfo;
  const CFileItem item;
  bool value = true;
  EXPECT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webVideo)));
  EXPECT_FALSE(value);
}

TEST(TestPlayerGUIInfo, HasWebViewFollowsShownView)
{
  CGUIInfoManager infoManager;
  const int webView = infoManager.TranslateString("Player.HasWebView");
  ASSERT_EQ(webView, PLAYER_HAS_WEB_VIEW);

  CPlayerGUIInfo playerInfo;
  const CFileItem item;
  const auto manager = CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>();
  ASSERT_FALSE(manager->HasBackend());
  bool value = true;
  ASSERT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webView)));
  EXPECT_FALSE(value);

  ASSERT_TRUE(
      manager->Start(std::make_unique<CFakeWebBackend>(), std::make_shared<CFakePageLayers>()));
  const WebViewId view = manager->OpenView(WebViewSetup(), std::make_shared<IWebViewOwner>());
  EXPECT_NE(view, INVALID_WEB_VIEW);
  EXPECT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webView)));
  EXPECT_FALSE(value);
  manager->SetViewVisible(view, true);
  EXPECT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webView)));
  EXPECT_TRUE(value);
  manager->SetViewVisible(view, false);
  EXPECT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webView)));
  EXPECT_FALSE(value);
  manager->SetViewVisible(view, true);
  manager->CloseView(view);
  EXPECT_TRUE(playerInfo.GetBool(value, &item, 0, CGUIInfo(webView)));
  EXPECT_FALSE(value);
  manager->Stop();
}
