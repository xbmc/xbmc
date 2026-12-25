/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebTextFocus.h"

#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
bool Parsed(const std::string& body)
{
  std::optional<WebTextField> field;
  return ParseTextFocusReport(body, field);
}
} // unnamed namespace

TEST(TestWebTextFocus, ReadsTheReportsOfTheScript)
{
  std::optional<WebTextField> field;
  ASSERT_TRUE(ParseTextFocusReport(
      R"(kodi-text-focus:1{"type":"search","text":"kodi","hidden":false,"editable":true,)"
      R"("reachable":true,"activated":true})",
      field));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->type, "search");
  EXPECT_EQ(field->text, "kodi");
  EXPECT_FALSE(field->hidden);
  EXPECT_TRUE(field->editable);
  EXPECT_TRUE(field->reachable);
  EXPECT_TRUE(field->activated);

  ASSERT_TRUE(ParseTextFocusReport("kodi-text-focus:0", field));
  EXPECT_FALSE(field);

  EXPECT_FALSE(Parsed("kodi-text-focus:1"));
  EXPECT_FALSE(Parsed("kodi-text-focus:1{"));
  EXPECT_FALSE(Parsed(R"(kodi-text-focus:1{"text":"kodi"})"));
  EXPECT_FALSE(Parsed("kodi-text-focus:"));
  EXPECT_FALSE(Parsed("kodi-text-focus:2"));
  EXPECT_FALSE(Parsed("kodi-key-systems:org.w3.clearkey="));
  EXPECT_FALSE(Parsed(R"({"method":"Manager.getKeyValues"})"));
  EXPECT_FALSE(Parsed(""));
}

TEST(TestWebTextFocus, KeepsNoTextOfAHiddenField)
{
  std::optional<WebTextField> field;
  ASSERT_TRUE(ParseTextFocusReport(
      R"(kodi-text-focus:1{"type":"password","text":"secret","hidden":true,"editable":true})",
      field));
  ASSERT_TRUE(field);
  EXPECT_TRUE(field->hidden);
  EXPECT_EQ(field->text, "");
  EXPECT_FALSE(field->reachable);
  EXPECT_FALSE(field->activated);
}

TEST(TestWebTextFocus, LeavesTheFieldAsItIsForAnyOtherRequest)
{
  std::optional<WebTextField> field = WebTextField{};
  EXPECT_FALSE(ParseTextFocusReport("kodi-key-systems:", field));
  EXPECT_TRUE(field);
}

// ETSI TS 102 796 V1.7.1 clause 10.2.2.1 names input elements of a type that takes text and
// textareas; editable elements take text the same way.
TEST(TestWebTextFocus, ReportsTheFieldsThatTakeText)
{
  const std::string script = TextFocusReportScript("__orb_bridge__");
  const std::vector<std::string> parts{"\"__orb_bridge__\"",
                                       "window.prompt.bind(window)",
                                       "JSON.stringify.bind(JSON)",
                                       "'kodi-text-focus:0'",
                                       "'kodi-text-focus:1'",
                                       "'focusin'",
                                       "'focusout'",
                                       "'input'",
                                       "'click'",
                                       "isTrusted",
                                       "HTMLInputElement",
                                       "HTMLTextAreaElement",
                                       "isContentEditable",
                                       "shadowRoot.activeElement",
                                       "MutationObserver",
                                       "readOnly",
                                       "inputMode !== 'none'",
                                       "frame.parent.document",
                                       "'search'",
                                       "'password'"};
  for (const std::string& part : parts)
    EXPECT_NE(script.find(part), std::string::npos) << part;
}

TEST(TestWebTextFocus, EntersTextAsTypingWould)
{
  const std::string script = TextEntryScript("a \"quoted\"\nline");
  const std::vector<std::string> parts{R"("a \"quoted\"\nline")",
                                       "contentDocument",
                                       "shadowRoot.activeElement",
                                       "select()",
                                       "execCommand(text ? 'insertText' : 'delete'",
                                       "getOwnPropertyDescriptor",
                                       "InputEvent"};
  for (const std::string& part : parts)
    EXPECT_NE(script.find(part), std::string::npos) << part;
}

TEST(TestWebTextFocus, ScrollsTheFieldAboveTheCoveredPart)
{
  const std::string script = TextFieldAboveScript(0.75f);
  EXPECT_NE(script.find("})(0.75);"), std::string::npos);
  EXPECT_NE(script.find("covered * window.innerHeight"), std::string::npos);
  EXPECT_NE(script.find("scrollingElement"), std::string::npos);
}
