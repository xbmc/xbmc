/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/File.h"
#include "test/TestUtils.h"
#include "web/filters/ContentRules.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
std::string Load(const std::string& name)
{
  std::vector<uint8_t> content;
  XFILE::CFile().LoadFile(XBMC_REF_FILE_PATH("xbmc/web/test/data/" + name), content);
  return {content.begin(), content.end()};
}
} // unnamed namespace

// data/filters.json holds the rules ConvertAdblockFilters() makes of data/filters.txt
TEST(TestContentRules, ConvertsAdblockFilters)
{
  const std::string filters = Load("filters.txt");
  ASSERT_FALSE(filters.empty());

  const ContentRules rules = ConvertAdblockFilters(filters);
  EXPECT_EQ(rules.json, Load("filters.json"));
  EXPECT_EQ(rules.count, 28U);
  EXPECT_EQ(FormatContentFilterStats(rules.stats),
            "network 15, network exceptions 3, cosmetic 7, cosmetic exceptions 7; skipped: "
            "extended cosmetic 6, regex 1, unsupported option 3, unsupported domain 2, non-ASCII "
            "2, badfilter 2");
}

TEST(TestContentRules, ReportsEachLine)
{
  std::vector<std::pair<size_t, size_t>> progress;
  const auto report = [&progress](size_t done, size_t total)
  { progress.emplace_back(done, total); };
  ConvertAdblockFilters("! list\n||a.example^\n", report);

  const std::vector<std::pair<size_t, size_t>> lines = {{1, 3}, {2, 3}, {3, 3}};
  EXPECT_EQ(progress, lines);
}

TEST(TestContentRules, ElementHidingExceptionsKeepTheirDomains)
{
  const ContentRules rules = ConvertAdblockFilters("@@$generichide,domain=a.example|~b.example\n"
                                                   "@@||x.example^$elemhide,domain=~c.example\n");

  EXPECT_EQ(rules.json,
            "[\n"
            R"({"trigger":{"url-filter":".*","resource-type":["top-document","child-document"],)"
            R"("if-domain":["*a.example"]},"action":{"type":"ignore-previous-rules"}},)"
            "\n"
            R"({"trigger":{"url-filter":"^[^:]+://+([^:/]+\\.)?x\\.example[^-.%a-zA-Z0-9_]",)"
            R"("resource-type":["top-document","child-document"],"unless-domain":["*c.example"]},)"
            R"("action":{"type":"ignore-previous-rules"}})"
            "\n]\n");
  EXPECT_EQ(rules.stats.cosmeticException, 2U);
}

TEST(TestContentRules, LeavesOutDocumentExceptionsForSomeDomains)
{
  const ContentRules rules = ConvertAdblockFilters("@@||ok.example^$document,domain=a.example\n");

  EXPECT_EQ(rules.json, "[\n]\n");
  EXPECT_EQ(rules.stats.unsupportedOption, 1U);
  EXPECT_EQ(rules.stats.networkException, 0U);
}

TEST(TestContentRules, ConvertsNothingToNoRules)
{
  const ContentRules rules = ConvertAdblockFilters("");
  EXPECT_EQ(rules.json, "[\n]\n");
  EXPECT_EQ(rules.count, 0U);
}
