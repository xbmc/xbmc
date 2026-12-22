/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebKeySystems.h"

#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
constexpr const char* SECRET = "00112233445566778899aabbccddeeff";

std::string Report(const std::string& entries, const std::string& secret = SECRET)
{
  return "kodi-key-systems:" + secret + ":" + entries;
}
} // namespace

TEST(TestWebKeySystems, TakesTheKeySystemsOfAReport)
{
  std::optional<std::vector<WebKeySystem>> keySystems{{{"stale", ""}}};
  ASSERT_TRUE(ParseKeySystemsReport(Report("com.widevine.alpha=SW_SECURE_DECODE;org.w3.clearkey="),
                                    SECRET, keySystems));

  const std::vector<WebKeySystem> expected = {{KEY_SYSTEM_WIDEVINE, "SW_SECURE_DECODE"},
                                              {KEY_SYSTEM_CLEARKEY, ""}};
  EXPECT_EQ(keySystems, expected);
}

TEST(TestWebKeySystems, TakesAReportOfNone)
{
  std::optional<std::vector<WebKeySystem>> keySystems{{{KEY_SYSTEM_WIDEVINE, ""}}};
  ASSERT_TRUE(ParseKeySystemsReport(Report(""), SECRET, keySystems));
  ASSERT_TRUE(keySystems.has_value());
  EXPECT_TRUE(keySystems->empty());
}

TEST(TestWebKeySystems, LeavesOutWhatIsNoKeySystemItAsksFor)
{
  std::optional<std::vector<WebKeySystem>> keySystems;
  ASSERT_TRUE(ParseKeySystemsReport(Report("com.example.drm=;com.apple.fairplay;"
                                           "com.apple.fairplay=;com.apple.fairplay=again"),
                                    SECRET, keySystems));

  const std::vector<WebKeySystem> expected = {{KEY_SYSTEM_FAIRPLAY, ""}};
  EXPECT_EQ(keySystems, expected);
}

TEST(TestWebKeySystems, TakesAReportOnlyWithTheSecretOfTheView)
{
  const std::string entries = "org.w3.clearkey=";
  const std::vector<std::string> bodies = {
      "kodi-key-systems:" + entries,
      Report(entries, ""),
      Report(entries, "ffeeddccbbaa99887766554433221100"),
      Report(entries, "00112233445566778899aabbccddee"),
      Report(entries, std::string(SECRET) + "00"),
  };
  for (const std::string& body : bodies)
  {
    std::optional<std::vector<WebKeySystem>> keySystems{{{"stale", ""}}};
    EXPECT_TRUE(ParseKeySystemsReport(body, SECRET, keySystems)) << body;
    EXPECT_FALSE(keySystems.has_value()) << body;
  }

  std::optional<std::vector<WebKeySystem>> keySystems;
  EXPECT_TRUE(ParseKeySystemsReport(Report(entries, ""), "", keySystems));
  EXPECT_FALSE(keySystems.has_value());
}

TEST(TestWebKeySystems, TellsOtherRequestsApart)
{
  std::optional<std::vector<WebKeySystem>> keySystems;
  EXPECT_FALSE(
      ParseKeySystemsReport(R"({"method":"Drm.getSupportedDRMSystemIDs"})", SECRET, keySystems));
  EXPECT_FALSE(ParseKeySystemsReport("", SECRET, keySystems));
  EXPECT_FALSE(ParseKeySystemsReport("kodi-key-systems", SECRET, keySystems));
}

TEST(TestWebKeySystems, WithholdingTakesEveryWayToTheKeySystems)
{
  const std::string& script = WithheldEncryptedMediaScript();
  EXPECT_NE(script.find("delete win.Navigator.prototype.requestMediaKeySystemAccess"),
            std::string::npos);
  const std::vector<std::string> names{"'mediaKeys'",           "'setMediaKeys'",
                                       "'onencrypted'",         "'onwaitingforkey'",
                                       "'webkitSetMediaKeys'",  "'MediaKeySystemAccess'",
                                       "'MediaKeys'",           "'MediaKeySession'",
                                       "'MediaKeyStatusMap'",   "'MediaKeyMessageEvent'",
                                       "'MediaEncryptedEvent'", "'WebKitMediaKeys'"};
  for (const std::string& name : names)
    EXPECT_NE(script.find(name), std::string::npos) << name;
  EXPECT_NE(script.find("withhold(window);"), std::string::npos);
}

// A frame with a document made by a script runs no document start script on every engine
TEST(TestWebKeySystems, WithholdingReachesTheFramesAScriptMakes)
{
  const std::string& script = WithheldEncryptedMediaScript();
  const std::vector<std::string> ways{
      "'appendChild'",   "'insertAdjacentHTML'", "'innerHTML'",      "'write'",
      "'contentWindow'", "'contentDocument'",    "MutationObserver", "addEventListener('load'"};
  for (const std::string& way : ways)
    EXPECT_NE(script.find(way), std::string::npos) << way;
}

TEST(TestWebKeySystems, ProbeReportsWithThePromptAndTheSecretOfTheView)
{
  const std::string script = KeySystemsProbeScript("__orb_bridge__", SECRET);
  EXPECT_NE(script.find("\"__orb_bridge__\""), std::string::npos);
  EXPECT_NE(script.find("'kodi-key-systems:' + secret + ':'"), std::string::npos);
  EXPECT_NE(script.find(std::string("\"") + SECRET + "\");"), std::string::npos);
  EXPECT_NE(script.find("navigator.requestMediaKeySystemAccess.bind(navigator)"),
            std::string::npos);
  EXPECT_NE(script.find(R"(["com.apple.fairplay","com.apple.fps"])"), std::string::npos);
}
