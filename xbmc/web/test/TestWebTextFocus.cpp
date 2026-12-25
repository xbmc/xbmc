/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebTextFocus.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

TEST(TestWebTextFocus, ReadsTheReportsOfTheScript)
{
  EXPECT_EQ(ParseTextFocusReport("kodi-text-focus:1"), true);
  EXPECT_EQ(ParseTextFocusReport("kodi-text-focus:0"), false);
  EXPECT_FALSE(ParseTextFocusReport("kodi-text-focus:"));
  EXPECT_FALSE(ParseTextFocusReport("kodi-text-focus:2"));
  EXPECT_FALSE(ParseTextFocusReport("kodi-key-systems:org.w3.clearkey="));
  EXPECT_FALSE(ParseTextFocusReport(R"({"method":"Manager.getKeyValues"})"));
  EXPECT_FALSE(ParseTextFocusReport(""));
}

// ETSI TS 102 796 V1.7.1 clause 10.2.2.1 names input elements of a type that takes text and
// textareas; editable elements take text the same way.
TEST(TestWebTextFocus, ReportsTheFieldsThatTakeText)
{
  const std::string script = TextFocusReportScript("__orb_bridge__");
  const std::vector<std::string> parts{"\"__orb_bridge__\"",
                                       "window.prompt.bind(window)",
                                       "'kodi-text-focus:'",
                                       "'focusin'",
                                       "'focusout'",
                                       "HTMLInputElement",
                                       "HTMLTextAreaElement",
                                       "isContentEditable",
                                       "shadowRoot.activeElement",
                                       "MutationObserver",
                                       "'search'",
                                       "'password'"};
  for (const std::string& part : parts)
    EXPECT_NE(script.find(part), std::string::npos) << part;
}
