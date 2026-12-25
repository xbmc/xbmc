/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebInputLimits.h"
#include "web/WebTextFocus.h"

#include <optional>
#include <string>
#include <utility>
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

TEST(TestWebTextFocus, MapsEachEnterKeyKeywordToItsValue)
{
  const std::vector<std::pair<std::string, WebEnterKey>> keywords = {
      {"enter", WebEnterKey::ENTER},
      {"done", WebEnterKey::DONE},
      {"go", WebEnterKey::GO},
      {"next", WebEnterKey::NEXT},
      {"previous", WebEnterKey::PREVIOUS},
      {"search", WebEnterKey::SEARCH},
      {"send", WebEnterKey::SEND}};
  for (const auto& [keyword, key] : keywords)
  {
    std::optional<WebTextField> field;
    const std::string body = R"(kodi-text-focus:1{"type":"text","enterKey":")" + keyword + "\"}";
    ASSERT_TRUE(ParseTextFocusReport(body, field)) << keyword;
    ASSERT_TRUE(field);
    EXPECT_EQ(field->enterKey, key) << keyword;
  }
}

TEST(TestWebTextFocus, DefaultsTheEnterKeyToDone)
{
  std::optional<WebTextField> field;
  ASSERT_TRUE(ParseTextFocusReport(R"(kodi-text-focus:1{"type":"text"})", field));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->enterKey, WebEnterKey::DONE);

  ASSERT_TRUE(ParseTextFocusReport(R"(kodi-text-focus:1{"type":"text","enterKey":"jump"})", field));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->enterKey, WebEnterKey::DONE);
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

TEST(TestWebTextFocus, BoundsTextInEveryReport)
{
  std::optional<WebTextField> field;
  std::optional<size_t> refusedSize = 1;
  const std::string prefix = R"(kodi-text-focus:1{"type":"text","editable":true,"text":")";
  const std::string suffix = R"("})";
  const std::string atBound(MAX_TEXT_FIELD_BYTES, 'a');
  ASSERT_TRUE(ParseTextFocusReport(prefix + atBound + suffix, field, &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->text, atBound);
  EXPECT_TRUE(field->editable);
  EXPECT_FALSE(refusedSize);

  const std::string tooLong = std::string(MAX_TEXT_FIELD_BYTES - 1, 'a') + "\xc3\xa9";
  ASSERT_TRUE(ParseTextFocusReport(prefix + tooLong + suffix, field, &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_TRUE(field->text.empty());
  EXPECT_FALSE(field->editable);
  ASSERT_TRUE(refusedSize);
  EXPECT_EQ(*refusedSize, MAX_TEXT_FIELD_BYTES + 1);

  ASSERT_TRUE(ParseTextFocusReport(
      R"(kodi-text-focus:1{"type":"text","text":"","editable":true,"textSize":8001})", field,
      &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_TRUE(field->text.empty());
  EXPECT_FALSE(field->editable);
  ASSERT_TRUE(refusedSize);
  EXPECT_EQ(*refusedSize, 8001u);

  ASSERT_TRUE(ParseTextFocusReport(
      R"(kodi-text-focus:1{"type":"text","text":"kept","editable":true,"textSize":8001})", field,
      &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->text, "kept");
  EXPECT_TRUE(field->editable);
  EXPECT_FALSE(refusedSize);

  ASSERT_TRUE(ParseTextFocusReport(prefix + tooLong + R"(","hidden":true})", field, &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_TRUE(field->hidden);
  EXPECT_TRUE(field->text.empty());
  EXPECT_TRUE(field->editable);
  EXPECT_FALSE(refusedSize);

  EXPECT_FALSE(ParseTextFocusReport("other request", field, &refusedSize));
  EXPECT_FALSE(refusedSize);
  ASSERT_TRUE(ParseTextFocusReport("kodi-text-focus:0", field, &refusedSize));
  EXPECT_FALSE(field);
  EXPECT_FALSE(refusedSize);
}

TEST(TestWebTextFocus, BoundsTheReportBeforeParsing)
{
  const std::string prefix = R"(kodi-text-focus:1{"type":"textarea","text":")";
  const std::string suffix =
      R"(","hidden":false,"editable":false,"reachable":false,"activated":false,)"
      R"("enterKey":"previous"})";
  EXPECT_EQ((prefix + suffix).size(), 136u);
  std::string body = prefix;
  for (size_t i = 0; i < MAX_TEXT_FIELD_BYTES; ++i)
    body += R"(\u0001)";
  body += suffix;
  ASSERT_EQ(body.size(), MAX_PAGE_REQUEST_BYTES);
  std::optional<WebTextField> field;
  std::optional<size_t> refusedSize = 1;
  ASSERT_TRUE(ParseTextFocusReport(body, field, &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->text, std::string(MAX_TEXT_FIELD_BYTES, '\1'));
  EXPECT_FALSE(refusedSize);

  body += ' ';
  refusedSize = 1;
  EXPECT_FALSE(ParseTextFocusReport(body, field, &refusedSize));
  ASSERT_TRUE(field);
  EXPECT_EQ(field->text, std::string(MAX_TEXT_FIELD_BYTES, '\1'));
  EXPECT_FALSE(refusedSize);
}

TEST(TestWebTextFocus, RefusesAReportPastTheDepthBound)
{
  std::optional<WebTextField> field;
  EXPECT_FALSE(
      ParseTextFocusReport(R"(kodi-text-focus:1{"type":"text","extra":{"nested":true}})", field));
  EXPECT_FALSE(ParseTextFocusReport(R"(kodi-text-focus:1{"type":"text","extra":[true]})", field));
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
                                       "text.length > maxText",
                                       "field.text = ''",
                                       "field.textSize = text.length",
                                       "field.editable = false",
                                       std::to_string(MAX_TEXT_FIELD_BYTES) + ");",
                                       "'search'",
                                       "'password'",
                                       "'enterkeyhint'"};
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

TEST(TestWebTextFocus, StepsToTheNextOrPreviousField)
{
  const std::string forward = TextFieldStepScript(true);
  const std::string backward = TextFieldStepScript(false);
  EXPECT_NE(forward, backward);
  EXPECT_NE(forward.find("focusedField"), std::string::npos);
  EXPECT_NE(backward.find("focusedField"), std::string::npos);
  EXPECT_NE(forward.find("(true);"), std::string::npos);
  EXPECT_NE(backward.find("(false);"), std::string::npos);
}

TEST(TestWebTextFocus, ScrollsTheFieldAboveTheCoveredPart)
{
  const std::string script = TextFieldAboveScript(0.75f);
  EXPECT_NE(script.find("})(0.75);"), std::string::npos);
  EXPECT_NE(script.find("covered * window.innerHeight"), std::string::npos);
  EXPECT_NE(script.find("scrollingElement"), std::string::npos);
}
