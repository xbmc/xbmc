/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/WebPlayerKeyboard.h"
#include "utils/Geometry.h"
#include "web/IWebViewOwner.h"
#include "web/WebTextFocus.h"
#include "web/WebViewManager.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebBackend.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
class CTestKeyboard : public CWebPlayerKeyboard
{
public:
  using CWebPlayerKeyboard::CWebPlayerKeyboard;

  std::vector<std::pair<std::string, bool>> m_shown;
  int m_closes{0};

protected:
  void ShowDialog(const std::string& text, bool hidden) override
  {
    m_shown.emplace_back(text, hidden);
  }
  void CloseDialog() override { ++m_closes; }
};

WebTextField Field(const std::string& text, bool hidden = false)
{
  WebTextField field;
  field.type = hidden ? "password" : "text";
  field.text = text;
  field.hidden = hidden;
  field.editable = true;
  field.reachable = true;
  return field;
}

const CRect PAGE(0.0f, 100.0f, 1920.0f, 1100.0f);

class TestWebPlayerKeyboard : public ::testing::Test
{
protected:
  void SetUp() override
  {
    auto backend = std::make_unique<CFakeWebBackend>();
    m_backend = backend.get();
    ASSERT_TRUE(m_manager->Start(std::move(backend), std::make_shared<CFakePageLayers>()));
    m_view = m_manager->OpenView(WebViewSetup(), std::make_shared<IWebViewOwner>());
    m_backend->m_scripts.clear();
  }

  std::vector<std::string> Scripts() const
  {
    std::vector<std::string> scripts;
    for (const auto& [view, script] : m_backend->m_scripts)
      scripts.push_back(script);
    return scripts;
  }

  std::shared_ptr<CWebViewManager> m_manager{std::make_shared<CWebViewManager>()};
  CFakeWebBackend* m_backend{nullptr};
  WebViewId m_view{INVALID_WEB_VIEW};
  std::shared_ptr<CTestKeyboard> m_keyboard{std::make_shared<CTestKeyboard>(m_manager)};
};
} // unnamed namespace

TEST_F(TestWebPlayerKeyboard, StartsFromWhatTheFieldHolds)
{
  EXPECT_TRUE(m_keyboard->Open(m_view, Field("kodi"), PAGE));
  EXPECT_TRUE(m_keyboard->Open(m_view, Field("other"), PAGE));
  EXPECT_TRUE(m_keyboard->IsOpen());
  ASSERT_EQ(m_keyboard->m_shown.size(), 1U);
  EXPECT_EQ(m_keyboard->m_shown[0], std::make_pair(std::string("kodi"), false));
}

TEST_F(TestWebPlayerKeyboard, StartsEmptyOnAHiddenField)
{
  EXPECT_TRUE(m_keyboard->Open(m_view, Field("secret", true), PAGE));
  ASSERT_EQ(m_keyboard->m_shown.size(), 1U);
  EXPECT_EQ(m_keyboard->m_shown[0], std::make_pair(std::string(), true));

  m_keyboard->Typed("n");
  EXPECT_EQ(Scripts(), std::vector<std::string>{TextEntryScript("n")});
}

TEST_F(TestWebPlayerKeyboard, OpensOnlyOnAFieldItMayEdit)
{
  WebTextField readOnly = Field("kodi");
  readOnly.editable = false;
  EXPECT_FALSE(m_keyboard->Open(m_view, readOnly, PAGE));
  EXPECT_FALSE(m_keyboard->IsOpen());
  EXPECT_TRUE(m_keyboard->m_shown.empty());
}

TEST_F(TestWebPlayerKeyboard, EntersEveryChangeAtOnce)
{
  m_keyboard->Open(m_view, Field("ko"), PAGE);
  m_keyboard->Typed("ko");
  m_keyboard->Typed("kod");
  m_keyboard->Typed("kodi");
  EXPECT_EQ(Scripts(), (std::vector<std::string>{TextEntryScript("kod"), TextEntryScript("kodi")}));
}

TEST_F(TestWebPlayerKeyboard, KeepsTheFieldAboveTheKeys)
{
  m_keyboard->Open(m_view, Field(""), PAGE);
  m_keyboard->Covering(600.0f);
  m_keyboard->Closed();
  EXPECT_FALSE(m_keyboard->IsOpen());
  EXPECT_EQ(Scripts(), std::vector<std::string>{TextFieldAboveScript(0.5f)});

  m_backend->m_scripts.clear();
  m_keyboard->Open(m_view, Field(""), PAGE);
  m_keyboard->Covering(1200.0f);
  EXPECT_TRUE(Scripts().empty());
}

TEST_F(TestWebPlayerKeyboard, OpensAgainAsSoonAsTheKeyboardClosed)
{
  m_keyboard->Open(m_view, Field("kodi"), PAGE);
  m_keyboard->Closed();
  EXPECT_TRUE(m_keyboard->Open(m_view, Field("kodi tv"), PAGE));
  ASSERT_EQ(m_keyboard->m_shown.size(), 2U);
  EXPECT_EQ(m_keyboard->m_shown[1], std::make_pair(std::string("kodi tv"), false));

  m_keyboard->Typed("kodi tv!");
  EXPECT_EQ(Scripts(), std::vector<std::string>{TextEntryScript("kodi tv!")});
}

TEST_F(TestWebPlayerKeyboard, ClosesOnlyAnOpenKeyboard)
{
  m_keyboard->Close();
  EXPECT_EQ(m_keyboard->m_closes, 0);

  m_keyboard->Open(m_view, Field(""), PAGE);
  m_keyboard->Close();
  EXPECT_EQ(m_keyboard->m_closes, 1);
}

TEST_F(TestWebPlayerKeyboard, EntersNothingOnceThePlayerEnded)
{
  m_keyboard->Open(m_view, Field(""), PAGE);
  m_keyboard->End();
  EXPECT_EQ(m_keyboard->m_closes, 1);

  m_keyboard->Typed("late");
  m_keyboard->Covering(600.0f);
  EXPECT_TRUE(Scripts().empty());
  m_keyboard->Closed();
  EXPECT_FALSE(m_keyboard->Open(m_view, Field(""), PAGE));
}
