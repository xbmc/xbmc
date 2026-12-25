/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/IWebKeyPolicy.h"
#include "web/WebKeyRouter.h"

#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
class CFakeKeyPolicy : public IWebKeyPolicy
{
public:
  bool KodiTakesKeys() const override { return m_kodiTakesKeys; }
  bool PageWantsKey(const WebKey& key) const override { return m_wanted.contains(key.code); }
  bool KeepsPress(const WebKey& key, bool pageWantsKey) const override
  {
    return m_kept.contains(key.code);
  }
  void OnKeyHeld(const WebKey& key) override { m_held.push_back(key.code); }
  bool DeliverKey(const WebKey& key, bool down, bool keptPress) override
  {
    if (!m_scripted.contains(key.code))
      return false;
    m_delivered.emplace_back(key.code, down, keptPress);
    return true;
  }

  bool m_kodiTakesKeys{false};
  std::set<int> m_wanted;
  std::set<int> m_kept;
  std::set<int> m_scripted;
  std::vector<int> m_held;
  std::vector<std::tuple<int, bool, bool>> m_delivered;
};

enum class Event
{
  PRESS,
  REPEAT,
  RELEASE,
  HELD,
  KODI_TAKES_KEYS,
  KODI_GIVES_KEYS,
};

struct Step
{
  Event event;
  int code;
  WebKeyTarget expected;
};

struct RouterCase
{
  std::string name;
  std::set<int> wanted;
  std::set<int> kept;
  std::set<int> scripted;
  bool combination;
  std::vector<Step> steps;
  std::vector<int> held;
  std::vector<std::tuple<int, bool, bool>> delivered;
};

void PrintTo(const RouterCase& routerCase, std::ostream* os)
{
  *os << routerCase.name;
}

constexpr int KEY_A = 1;
constexpr int KEY_B = 2;
constexpr auto PAGE = WebKeyTarget::PAGE;
constexpr auto KODI = WebKeyTarget::KODI;
constexpr auto NONE = WebKeyTarget::NONE;
constexpr auto HOLD = WebKeyTarget::HOLD;

const std::vector<RouterCase> ROUTER_CASES = {
    {"PageGetsAKeyItWants",
     {KEY_A},
     {},
     {},
     false,
     {{Event::PRESS, KEY_A, PAGE}, {Event::REPEAT, KEY_A, PAGE}, {Event::RELEASE, KEY_A, PAGE}},
     {},
     {}},
    {"KodiGetsAKeyThePageDidNotAskFor",
     {KEY_A},
     {},
     {},
     false,
     {{Event::PRESS, KEY_B, KODI}, {Event::RELEASE, KEY_B, KODI}},
     {},
     {}},
    {"KodiGetsKeyCombinations",
     {KEY_A},
     {},
     {},
     true,
     {{Event::PRESS, KEY_A, KODI}, {Event::RELEASE, KEY_A, KODI}},
     {},
     {}},
    {"APressToKodiStaysWithKodiUntilItsRelease",
     {KEY_A},
     {},
     {},
     false,
     {{Event::KODI_TAKES_KEYS, 0, NONE},
      {Event::PRESS, KEY_A, KODI},
      {Event::KODI_GIVES_KEYS, 0, NONE},
      {Event::REPEAT, KEY_A, KODI},
      {Event::RELEASE, KEY_A, KODI},
      {Event::PRESS, KEY_A, PAGE}},
     {},
     {}},
    {"APressToThePageStaysWithThePageUntilItsRelease",
     {KEY_A},
     {},
     {},
     false,
     {{Event::PRESS, KEY_A, PAGE},
      {Event::KODI_TAKES_KEYS, 0, NONE},
      {Event::REPEAT, KEY_A, PAGE},
      {Event::RELEASE, KEY_A, PAGE},
      {Event::PRESS, KEY_A, KODI}},
     {},
     {}},
    {"AKeptPressGoesOnRelease",
     {KEY_A},
     {KEY_A},
     {},
     false,
     {{Event::PRESS, KEY_A, HOLD}, {Event::REPEAT, KEY_A, NONE}, {Event::RELEASE, KEY_A, PAGE}},
     {},
     {}},
    {"AKeptPressOfAKeyThePageDidNotAskForGoesToKodi",
     {},
     {KEY_A},
     {},
     false,
     {{Event::PRESS, KEY_A, HOLD}, {Event::RELEASE, KEY_A, KODI}},
     {},
     {}},
    {"AHeldPressIsALongPress",
     {KEY_A},
     {KEY_A},
     {},
     false,
     {{Event::PRESS, KEY_A, HOLD},
      {Event::HELD, KEY_A, NONE},
      {Event::REPEAT, KEY_A, NONE},
      {Event::RELEASE, KEY_A, NONE},
      {Event::PRESS, KEY_A, HOLD}},
     {KEY_A},
     {}},
    {"AHoldEndingWhileKodiTakesKeysIsDropped",
     {KEY_A},
     {KEY_A},
     {},
     false,
     {{Event::PRESS, KEY_A, HOLD},
      {Event::KODI_TAKES_KEYS, 0, NONE},
      {Event::HELD, KEY_A, NONE},
      {Event::RELEASE, KEY_A, KODI}},
     {},
     {}},
    {"ThePolicyDeliversTheKeysItScripts",
     {KEY_A},
     {},
     {KEY_A},
     false,
     {{Event::PRESS, KEY_A, NONE}, {Event::RELEASE, KEY_A, NONE}},
     {},
     {{KEY_A, true, false}, {KEY_A, false, false}}},
    {"ThePolicyDeliversTheRestOfAPressItDelivered",
     {KEY_A},
     {},
     {KEY_A},
     false,
     {{Event::PRESS, KEY_A, NONE},
      {Event::KODI_TAKES_KEYS, 0, NONE},
      {Event::REPEAT, KEY_A, NONE},
      {Event::RELEASE, KEY_A, NONE}},
     {},
     {{KEY_A, true, false}, {KEY_A, true, false}, {KEY_A, false, false}}},
    {"ThePolicyDeliversAKeptPressWithItsRelease",
     {KEY_A},
     {KEY_A},
     {KEY_A},
     false,
     {{Event::PRESS, KEY_A, HOLD}, {Event::RELEASE, KEY_A, NONE}},
     {},
     {{KEY_A, false, true}}},
};

class TestWebKeyRouter : public ::testing::TestWithParam<RouterCase>
{
};
} // unnamed namespace

TEST_P(TestWebKeyRouter, RoutesKeys)
{
  const RouterCase& routerCase = GetParam();
  CFakeKeyPolicy policy;
  policy.m_wanted = routerCase.wanted;
  policy.m_kept = routerCase.kept;
  policy.m_scripted = routerCase.scripted;
  CWebKeyRouter router(policy);

  for (size_t i = 0; i < routerCase.steps.size(); ++i)
  {
    const Step& step = routerCase.steps[i];
    WebKey key;
    key.code = step.code;
    key.combination = routerCase.combination;
    WebKeyTarget target = NONE;
    switch (step.event)
    {
      case Event::PRESS:
        target = router.OnKey(key, true, false);
        break;
      case Event::REPEAT:
        target = router.OnKey(key, true, true);
        break;
      case Event::RELEASE:
        target = router.OnKey(key, false, false);
        break;
      case Event::HELD:
        router.OnKeyHeld();
        break;
      case Event::KODI_TAKES_KEYS:
      case Event::KODI_GIVES_KEYS:
        policy.m_kodiTakesKeys = step.event == Event::KODI_TAKES_KEYS;
        break;
    }
    EXPECT_EQ(target, step.expected) << "step " << i;
  }
  EXPECT_EQ(policy.m_held, routerCase.held);
  EXPECT_EQ(policy.m_delivered, routerCase.delivered);
}

INSTANTIATE_TEST_SUITE_P(WebKeyRouter,
                         TestWebKeyRouter,
                         ::testing::ValuesIn(ROUTER_CASES),
                         [](const auto& info) { return info.param.name; });

TEST(TestWebKeyRouterModifierKey, ItsReleaseCarryingItselfGoesWhereItsPressWent)
{
  CFakeKeyPolicy policy;
  policy.m_wanted = {KEY_A};
  CWebKeyRouter router(policy);
  WebKey shift;
  shift.code = KEY_A;

  EXPECT_EQ(router.OnKey(shift, true, false), WebKeyTarget::PAGE);
  shift.combination = true;
  EXPECT_EQ(router.OnKey(shift, true, true), WebKeyTarget::PAGE);
  EXPECT_EQ(router.OnKey(shift, false, false), WebKeyTarget::PAGE);
  EXPECT_EQ(router.OnKey(shift, true, false), WebKeyTarget::KODI);
}

TEST(TestWebKeyRouterRemoteKeys, LeavesTheKeysThePageWantsToTheCaller)
{
  CFakeKeyPolicy policy;
  policy.m_wanted = {KEY_A};
  CWebKeyRouter router(policy);
  WebKey key;
  key.code = KEY_A;
  EXPECT_EQ(router.OnRemoteKey(key), WebKeyTarget::PAGE);
  key.code = KEY_B;
  EXPECT_EQ(router.OnRemoteKey(key), WebKeyTarget::KODI);
  EXPECT_TRUE(policy.m_delivered.empty());
}

TEST(TestWebKeyRouterRemoteKeys, LeavesAllKeysToKodiWhileItTakesThem)
{
  CFakeKeyPolicy policy;
  policy.m_wanted = {KEY_A};
  policy.m_kodiTakesKeys = true;
  CWebKeyRouter router(policy);
  WebKey key;
  key.code = KEY_A;
  EXPECT_EQ(router.OnRemoteKey(key), WebKeyTarget::KODI);
}

TEST(TestWebKeyRouterRemoteKeys, LetsThePolicyDeliverPressAndRelease)
{
  CFakeKeyPolicy policy;
  policy.m_wanted = {KEY_A};
  policy.m_scripted = {KEY_A};
  CWebKeyRouter router(policy);
  WebKey key;
  key.code = KEY_A;
  EXPECT_EQ(router.OnRemoteKey(key), WebKeyTarget::NONE);
  const std::vector<std::tuple<int, bool, bool>> delivered = {{KEY_A, false, true}};
  EXPECT_EQ(policy.m_delivered, delivered);
}
