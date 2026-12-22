/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/WebPlayerViewOwner.h"
#include "threads/Event.h"
#include "utils/Geometry.h"

#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
class CFakePlayer : public IWebPlayerView
{
public:
  void OnViewCreated(WebViewId view) override
  {
    ++m_calls;
    if (!m_waitInCreated)
      return;
    m_inCall.Set();
    m_callDone.Wait();
  }
  void OnViewEnded(bool error) override
  {
    ++m_calls;
    m_ends.push_back(error);
  }
  WebKeyTarget OnViewKey(const WebKey& key, bool down, bool repeat) override
  {
    ++m_calls;
    return WebKeyTarget::PAGE;
  }
  void OnViewKeyHeld() override { ++m_calls; }
  void OnViewTextField(const std::optional<WebTextField>& field) override
  {
    ++m_calls;
    m_textFields.push_back(field);
  }
  void OnViewMediaState(const WebMediaState& state) override
  {
    ++m_calls;
    m_mediaStates.push_back(state);
  }

  int m_calls{0};
  std::vector<bool> m_ends;
  std::vector<std::optional<WebTextField>> m_textFields;
  std::vector<WebMediaState> m_mediaStates;
  bool m_waitInCreated{false};
  CEvent m_inCall;
  CEvent m_callDone;
};

class CFakePages : public IWebViewOwner
{
public:
  void OnViewCreated(WebViewId view) override { m_calls.emplace_back("created"); }
  void OnViewClosed(WebViewId view) override { m_calls.emplace_back("closed"); }
  void OnViewNewDocument(WebViewId view, const std::string& url) override
  {
    m_calls.emplace_back("document " + url);
  }
  std::string OnViewPageRequest(WebViewId view, const std::string& body) override
  {
    return "answer to " + body;
  }
  std::optional<WebResource> OnViewResourceRequest(WebViewId view, const std::string& url) override
  {
    WebResource resource;
    resource.body = url;
    return resource;
  }
  WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat) override
  {
    m_calls.emplace_back("key");
    return WebKeyTarget::HOLD;
  }
  void OnViewTextField(WebViewId view, const std::optional<WebTextField>& field) override
  {
    m_calls.emplace_back("text field");
  }
  void OnViewMediaState(WebViewId view, const WebMediaState& state) override
  {
    m_calls.emplace_back("media state");
  }

  std::vector<std::string> m_calls;
};
} // unnamed namespace

TEST(TestWebPlayerViewOwner, TellsThePlayerOfTheFocusedTextField)
{
  CFakePlayer player;
  CWebPlayerViewOwner owner(player);
  WebTextField field;
  field.type = "search";

  owner.OnViewTextField(1, field);
  owner.OnViewTextField(1, std::nullopt);
  ASSERT_EQ(player.m_textFields.size(), 2U);
  EXPECT_EQ(player.m_textFields[0], field);
  EXPECT_FALSE(player.m_textFields[1]);

  owner.Detach();
  owner.OnViewTextField(1, field);
  EXPECT_EQ(player.m_textFields.size(), 2U);
}

TEST(TestWebPlayerViewOwner, LeavesTheTextFieldToThePagesOwner)
{
  CFakePlayer player;
  const auto pages = std::make_shared<CFakePages>();
  CWebPlayerViewOwner owner(player, pages);

  owner.OnViewTextField(1, WebTextField{});
  EXPECT_EQ(pages->m_calls, std::vector<std::string>{"text field"});
  EXPECT_TRUE(player.m_textFields.empty());
}

TEST(TestWebPlayerViewOwner, EndsThePlayWhenThePageAsksToLeave)
{
  CFakePlayer player;
  CWebPlayerViewOwner owner(player);

  owner.OnViewExit(1);
  EXPECT_EQ(player.m_ends, std::vector<bool>{false});

  owner.Detach();
  owner.OnViewExit(1);
  EXPECT_EQ(player.m_ends, std::vector<bool>{false});
}

TEST(TestWebPlayerViewOwner, LeavesThePagesToTheirOwner)
{
  CFakePlayer player;
  const auto pages = std::make_shared<CFakePages>();
  CWebPlayerViewOwner owner(player, pages);

  owner.OnViewCreated(1);
  owner.OnViewNewDocument(1, "http://example.org/");
  EXPECT_EQ(owner.OnViewPageRequest(1, "{}"), "answer to {}");
  EXPECT_EQ(owner.OnViewKey(1, WebKey{}, true, false), WebKeyTarget::HOLD);
  const std::optional<WebResource> resource = owner.OnViewResourceRequest(1, "orb://player");
  ASSERT_TRUE(resource.has_value());
  EXPECT_EQ(resource->body, "orb://player");
  owner.OnViewClosed(1);

  EXPECT_EQ(pages->m_calls,
            (std::vector<std::string>{"created", "document http://example.org/", "key", "closed"}));
  EXPECT_EQ(player.m_calls, 2);
  EXPECT_EQ(player.m_ends, std::vector<bool>{false});
}

TEST(TestWebPlayerViewOwner, TellsThePointerAreaThePlayerPublished)
{
  CFakePlayer player;
  CWebPlayerViewOwner owner(player);
  const CRect area(0.0f, 0.0f, 1280.0f, 720.0f);

  EXPECT_FALSE(owner.OnViewPointerArea(1).has_value());
  owner.SetPointerArea(area);
  EXPECT_EQ(owner.OnViewPointerArea(1), std::optional<CRect>(area));
  owner.Detach();
  EXPECT_EQ(owner.OnViewPointerArea(1), std::optional<CRect>(area));
  EXPECT_EQ(player.m_calls, 0);
}

TEST(TestWebPlayerViewOwner, TellsWhetherThePageTakesTheKeysThePlayerPublished)
{
  CFakePlayer player;
  CWebPlayerViewOwner owner(player);

  EXPECT_TRUE(owner.OnViewTakesKeys(1));
  owner.SetTakesKeys(false);
  EXPECT_FALSE(owner.OnViewTakesKeys(1));
  owner.Detach();
  EXPECT_FALSE(owner.OnViewTakesKeys(1));
  EXPECT_EQ(player.m_calls, 0);
}

TEST(TestWebPlayerViewOwner, TellsWhereThePlayerPublishedThePage)
{
  CFakePlayer player;
  CWebPlayerViewOwner owner(player);
  const CRect page(240.0f, 0.0f, 1680.0f, 1080.0f);

  EXPECT_TRUE(owner.OnViewPageRect(1).IsEmpty());
  owner.SetPageRect(page);
  EXPECT_EQ(owner.OnViewPageRect(1), page);
  owner.Detach();
  EXPECT_EQ(owner.OnViewPageRect(1), page);
  EXPECT_EQ(player.m_calls, 0);
}

// The view manager asks for the area on the render thread, which the player showing its view, as
// its view was created, may wait for. A regression leaves this test waiting for ever.
TEST(TestWebPlayerViewOwner, TellsThePointerAreaWhileTheBackendIsInThePlayer)
{
  CFakePlayer player;
  player.m_waitInCreated = true;
  CWebPlayerViewOwner owner(player);
  owner.SetPointerArea(CRect(0.0f, 0.0f, 1280.0f, 720.0f));

  std::thread backend([&owner]() { owner.OnViewCreated(1); });
  player.m_inCall.Wait();
  const std::optional<CRect> area = owner.OnViewPointerArea(1);
  player.m_callDone.Set();
  backend.join();

  EXPECT_TRUE(area.has_value());
  EXPECT_EQ(player.m_calls, 1);
}

// Keys come on Kodi's GUI thread, which the player showing its view, as its view was created, may
// wait for. A regression leaves this test waiting for ever.
TEST(TestWebPlayerViewOwner, HandsAKeyToThePlayerWhileTheBackendIsInIt)
{
  CFakePlayer player;
  player.m_waitInCreated = true;
  CWebPlayerViewOwner owner(player);

  std::thread backend([&owner]() { owner.OnViewCreated(1); });
  player.m_inCall.Wait();
  const WebKeyTarget target = owner.OnViewKey(1, WebKey{}, true, false);
  player.m_callDone.Set();
  backend.join();

  EXPECT_EQ(target, WebKeyTarget::PAGE);
  EXPECT_EQ(player.m_calls, 2);
}

TEST(TestWebPlayerViewOwner, TellsThePlayerWhatThePagePlays)
{
  CFakePlayer player;
  CWebPlayerViewOwner owner(player);

  owner.OnViewMediaState(1, {true, false, true});
  owner.OnViewMediaState(1, {true, false, false});
  EXPECT_EQ(player.m_mediaStates,
            (std::vector<WebMediaState>{{true, false, true}, {true, false, false}}));

  owner.Detach();
  owner.OnViewMediaState(1, {false, true, true});
  EXPECT_EQ(player.m_mediaStates.size(), 2U);
}

TEST(TestWebPlayerViewOwner, TellsThePlayerAndThePagesOwnerWhatThePagePlays)
{
  CFakePlayer player;
  const auto pages = std::make_shared<CFakePages>();
  CWebPlayerViewOwner owner(player, pages);

  owner.OnViewMediaState(1, {false, true, true});
  EXPECT_EQ(pages->m_calls, std::vector<std::string>{"media state"});
  EXPECT_EQ(player.m_mediaStates, (std::vector<WebMediaState>{{false, true, true}}));
}
