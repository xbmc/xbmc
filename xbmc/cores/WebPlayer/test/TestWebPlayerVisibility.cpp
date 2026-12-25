/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/WebPlayerVisibility.h"
#include "web/IWebViewOwner.h"
#include "web/WebViewManager.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebBackend.h"

#include <memory>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
class COwner : public IWebViewOwner
{
};

class TestWebPlayerVisibility : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ForgetStorageProfiles();
    auto backend = std::make_unique<CFakeWebBackend>();
    m_backend = backend.get();
    ASSERT_TRUE(m_manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));
    m_view = m_manager.OpenView(WebViewSetup(), std::make_shared<COwner>());
    ASSERT_NE(m_view, INVALID_WEB_VIEW);
    m_visibility.Reset();
    m_visibility.ViewCreated();
  }

  void TearDown() override
  {
    m_manager.Stop();
    ForgetStorageProfiles();
  }

  bool Shown() { return m_backend->m_visible[m_view]; }

  CWebViewManager m_manager{[]() {}};
  CFakeWebBackend* m_backend{nullptr};
  WebViewId m_view{INVALID_WEB_VIEW};
  CWebPlayerVisibility m_visibility{[this](bool shown)
                                    { m_manager.SetViewVisible(m_view, shown); }};
};
} // namespace

TEST_F(TestWebPlayerVisibility, BehindWindowsKeepsThePageShownUntilThePlayEnds)
{
  EXPECT_TRUE(Shown());
  ASSERT_TRUE(m_visibility.Start(true, false));
  m_visibility.Update(false);
  EXPECT_TRUE(Shown());
  m_visibility.Update(true);
  m_visibility.Update(false);
  EXPECT_TRUE(Shown());
  m_visibility.End();
  EXPECT_FALSE(Shown());
}

TEST_F(TestWebPlayerVisibility, StartsOncePerPlay)
{
  ASSERT_TRUE(m_visibility.Start(true, false));
  EXPECT_FALSE(m_visibility.Start(true, false));
  EXPECT_TRUE(Shown());

  m_visibility.End();
  m_visibility.Reset();
  m_visibility.ViewCreated();
  EXPECT_TRUE(m_visibility.Start(true, false));
  EXPECT_TRUE(Shown());
}

TEST_F(TestWebPlayerVisibility, WithoutBehindWindowsUsesTheActiveWebWindow)
{
  ASSERT_TRUE(m_visibility.Start(false, false));
  m_visibility.Update(false);
  EXPECT_FALSE(Shown());
  m_visibility.Update(true);
  EXPECT_TRUE(Shown());
  m_visibility.Update(false);
  EXPECT_FALSE(Shown());
}

TEST_F(TestWebPlayerVisibility, AwaitsTheFullscreenWindowWhenStartAskedForIt)
{
  ASSERT_TRUE(m_visibility.Start(false, true));
  m_visibility.Update(false);
  EXPECT_TRUE(Shown());
  m_visibility.Update(true);
  m_visibility.Update(false);
  EXPECT_FALSE(Shown());
}

TEST_F(TestWebPlayerVisibility, StopsAwaitingTheFullscreenWindowWhenPlayEnds)
{
  ASSERT_TRUE(m_visibility.Start(false, true));
  m_visibility.End();
  m_visibility.Update(false);
  EXPECT_FALSE(Shown());
}
