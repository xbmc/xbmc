/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/GUIFont.h"
#include "guilib/GUITextLayout.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

// CGUITextLayout::Filter strips recognised format tags and returns the
// remaining plain UTF-8 text. It is used here as the test entry point for
// ParseText tag-parsing logic introduced in PRs #28280 and #28356.
//
// [COLOR] tags are not tested here because they call into CServiceBroker
// and require a full service-broker setup.

namespace
{

std::string Filter(const std::string& input)
{
  std::string text = input;
  CGUITextLayout::Filter(text);
  return text;
}

} // namespace

struct TagTestParam
{
  std::string input;
  std::string expected;
};

class TestGUITextLayoutFilterTags : public testing::TestWithParam<TagTestParam>
{
};

TEST_P(TestGUITextLayoutFilterTags, ReturnsExpectedText)
{
  EXPECT_EQ(GetParam().expected, Filter(GetParam().input));
}

static const std::vector<TagTestParam> filterTestCases{
    // Plain text
    {"", ""},
    {"Hello world", "Hello world"},

    // Matched style tags
    {"[B]bold[/B]", "bold"},
    {"[I]italic[/I]", "italic"},
    {"[LIGHT]text[/LIGHT]", "text"},
    {"prefix [B]bold[/B] suffix", "prefix bold suffix"},

    // Case-transform tags also apply the transform
    {"[UPPERCASE]hello[/UPPERCASE]", "HELLO"},
    {"[LOWERCASE]HELLO[/LOWERCASE]", "hello"},
    {"[CAPITALIZE]hello world[/CAPITALIZE]", "Hello World"},

    // CR tag becomes newline
    {"a[CR]b", "a\nb"},

    // TABS tag inserts the specified number of tab characters
    {"[TABS]1[/TABS]label", "\tlabel"},
    {"[TABS]2[/TABS]label", "\t\tlabel"},
    {"[TABS]3[/TABS]label", "\t\t\tlabel"},

    // Unmatched [TABS] without [/TABS]: the tag token is consumed but no
    // tabs are emitted; content after the tag passes through unchanged.
    {"[TABS]1 label", "1 label"},
    {"label[/TABS]", "label"},

    // Nested identical tags (PR #28280)
    {"[B][B]text[/B][/B]", "text"},
    {"[B][B][B]text[/B][/B][/B]", "text"},
    {"[I][I]text[/I][/I]", "text"},
    {"[LIGHT][LIGHT]text[/LIGHT][/LIGHT]", "text"},
    {"[UPPERCASE][UPPERCASE]hello[/UPPERCASE][/UPPERCASE]", "HELLO"},
    {"[LOWERCASE][LOWERCASE]HELLO[/LOWERCASE][/LOWERCASE]", "hello"},
    {"[CAPITALIZE][CAPITALIZE]hello world[/CAPITALIZE][/CAPITALIZE]", "Hello World"},

    // Unmatched opening tags (PR #28356 lookahead)
    {"[B]no close", "no close"},
    {"[I]no close", "no close"},
    {"[LIGHT]no close", "no close"},
    {"[UPPERCASE]no close", "no close"},
    {"[LOWERCASE]no close", "no close"},
    {"[CAPITALIZE]no close", "no close"},
    {"text[B]", "text"},

    // Unmatched closing tags
    {"[/B]text", "text"},
    {"text [/B] more", "text  more"},
    {"text [/I] more", "text  more"},
    {"text [/LIGHT] more", "text  more"},
    {"text [/UPPERCASE] more", "text  more"},
    {"text [/LOWERCASE] more", "text  more"},
    {"text [/CAPITALIZE] more", "text  more"},
    {"[B]text[/B][/B]", "text"},
    {"[B][B]text[/B][/B][/B]", "text"},
    {"[/B][/B][/B][B]valid[/B]", "valid"},
    {"[B]first[/B] [/B] [B]second[/B]", "first  second"},

    // Mixed / edge cases
    {"[B]first[/B] mid [B]second[/B]", "first mid second"},
    {"[B][I]bold+italic[/I][/B]", "bold+italic"},
    {"[B][I][LIGHT]content[/LIGHT][/I][/B]", "content"},
    {"[B][I]text[/B][/I]", "text"},
    {"[B][B]styled[/B][/B] plain", "styled plain"},
    {"[B][/B]", ""},
    {"[B][B][/B][/B]", ""},
    {"[b]text[/b]", "[b]text[/b]"},

    // Characters beyond the Basic Multilingual Plane
    {"\xF0\x9F\xA4\xAF text", "\xF0\x9F\xA4\xAF text"},
    {"[B]\xF0\x9F\xA4\xAF[/B] text", "\xF0\x9F\xA4\xAF text"},
    {"[UPPERCASE]a\xF0\x9F\x98\x80"
     "b[/UPPERCASE]",
     "A\xF0\x9F\x98\x80"
     "B"},
};

INSTANTIATE_TEST_SUITE_P(TestGUITextLayoutFilter,
                         TestGUITextLayoutFilterTags,
                         testing::ValuesIn(filterTestCases));

TEST(TestGUITextLayoutFilter, VeryLongPlainText)
{
  const std::string text(10000, 'A');
  EXPECT_EQ(text, Filter(text));
}

TEST(TestGUITextLayoutFilter, VeryLongNestedBold)
{
  const std::string inner(5000, 'X');
  EXPECT_EQ(inner, Filter("[B]" + inner + "[/B]"));
}

TEST(TestGUITextLayoutFilter, DeeplyNested100Levels)
{
  std::string open, close;
  for (int i = 0; i < 100; ++i)
  {
    open += "[B]";
    close = "[/B]" + close;
  }
  EXPECT_EQ("deep", Filter(open + "deep" + close));
}

TEST(TestGUITextLayoutFilter, DeeplyNested100Levels_OneMissingClose)
{
  // 100 opens, 99 closes - outermost [B] has no matching close so is ignored.
  // Parser must not crash; content must be extracted.
  std::string open, close;
  for (int i = 0; i < 100; ++i)
    open += "[B]";
  for (int i = 0; i < 99; ++i)
    close += "[/B]";
  const std::string result = Filter(open + "deep" + close);
  EXPECT_NE(result.find("deep"), std::string::npos);
}

namespace
{
class TestTextLayout : public CGUITextLayout
{
public:
  TestTextLayout() : CGUITextLayout(nullptr, false) {}

  std::vector<bool> LinesRightToLeft() const
  {
    std::vector<bool> result;
    for (const CGUIString& line : m_lines)
      result.push_back(line.m_rightToLeft);
    return result;
  }
};
} // unnamed namespace

TEST(TestGUITextLayoutDirection, FollowsTheFirstLetter)
{
  TestTextLayout layout;
  EXPECT_FALSE(layout.IsRightToLeft());

  layout.Update("Hello");
  EXPECT_FALSE(layout.IsRightToLeft());
  layout.Update("سلام");
  EXPECT_TRUE(layout.IsRightToLeft());
  layout.Update("שלום");
  EXPECT_TRUE(layout.IsRightToLeft());

  // digits, punctuation and style tags have no direction of their own
  layout.Update("\"2001: שלום\"");
  EXPECT_TRUE(layout.IsRightToLeft());
  layout.Update("[B]שלום[/B] Hello");
  EXPECT_TRUE(layout.IsRightToLeft());
  layout.Update("Hello שלום");
  EXPECT_FALSE(layout.IsRightToLeft());
  layout.Update("12:30");
  EXPECT_FALSE(layout.IsRightToLeft());
}

TEST(TestGUITextLayoutDirection, LooksInsideIsolatesIfThereIsNoLetterOutside)
{
  // as CListFormatter::Format() puts each item between FSI and PDI
  TestTextLayout layout;
  layout.Update("\u2068שלום\u2069");
  EXPECT_TRUE(layout.IsRightToLeft());
  layout.Update("\u2068Hello\u2069");
  EXPECT_FALSE(layout.IsRightToLeft());
  layout.Update("\u2068שלום\u2069, \u2068Hello\u2069");
  EXPECT_TRUE(layout.IsRightToLeft());
  layout.Update("\u206812:30\u2069");
  EXPECT_FALSE(layout.IsRightToLeft());

  layout.Update("Hello \u2068שלום\u2069");
  EXPECT_FALSE(layout.IsRightToLeft());
  layout.Update("\u2068Hello\u2069 שלום");
  EXPECT_TRUE(layout.IsRightToLeft());
}

TEST(TestGUITextLayoutDirection, StaysLeftToRightIfForced)
{
  TestTextLayout layout;
  layout.Update("שלום", 0, false, true);
  EXPECT_FALSE(layout.IsRightToLeft());
}

TEST(TestGUITextLayoutDirection, IsSetForEachParagraph)
{
  TestTextLayout layout;
  layout.Update("Hello[CR]שלום[CR][CR]Hello");
  EXPECT_EQ((std::vector<bool>{false, true, false, false}), layout.LinesRightToLeft());
  EXPECT_TRUE(layout.HasBothDirections());

  layout.Update("שלום[CR][CR]שלום");
  EXPECT_FALSE(layout.HasBothDirections());
}

TEST(TestGUITextLayoutAlignment, StartIsTheSideTheTextIsReadFrom)
{
  EXPECT_EQ(XBFONT_RIGHT, CGUITextLayout::ResolveAlignment(XBFONT_START, true));
  EXPECT_EQ(XBFONT_LEFT, CGUITextLayout::ResolveAlignment(XBFONT_START, false));
  EXPECT_EQ(XBFONT_RIGHT | XBFONT_CENTER_Y,
            CGUITextLayout::ResolveAlignment(XBFONT_START | XBFONT_CENTER_Y, true));
}

TEST(TestGUITextLayoutAlignment, StartCutsTheEndOfTheText)
{
  EXPECT_EQ(XBFONT_RIGHT | XBFONT_TRUNCATED_LEFT,
            CGUITextLayout::ResolveAlignment(XBFONT_START | XBFONT_TRUNCATED, true));
  EXPECT_EQ(XBFONT_LEFT | XBFONT_TRUNCATED,
            CGUITextLayout::ResolveAlignment(XBFONT_START | XBFONT_TRUNCATED, false));
  for (const bool rightToLeft : {true, false})
  {
    EXPECT_EQ(XBFONT_RIGHT | XBFONT_TRUNCATED,
              CGUITextLayout::ResolveAlignment(XBFONT_RIGHT | XBFONT_TRUNCATED, rightToLeft));
    EXPECT_TRUE(
        CGUITextLayout::ResolveAlignment(XBFONT_START | XBFONT_TRUNCATED_LEFT, rightToLeft) &
        XBFONT_TRUNCATED_LEFT);
  }
}

TEST(TestGUITextLayoutAlignment, OtherAlignmentsAreKept)
{
  for (const uint32_t alignment : {XBFONT_LEFT, XBFONT_RIGHT, XBFONT_CENTER_X, XBFONT_JUSTIFIED})
  {
    EXPECT_EQ(alignment, CGUITextLayout::ResolveAlignment(alignment, true));
    EXPECT_EQ(alignment, CGUITextLayout::ResolveAlignment(alignment, false));
  }
}
