/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace KODI::WEB
{

//! The most rules a list holds: maxRuleCount of WebKit's ContentExtensionParser.cpp
constexpr unsigned int MAX_CONTENT_RULES = 150000;

/*!
 * The filters of a list by what became of them.
 */
struct ContentFilterStats
{
  unsigned int network{0};
  unsigned int networkException{0};
  unsigned int cosmetic{0};
  unsigned int cosmeticException{0};
  // left out
  unsigned int extendedCosmetic{0};
  unsigned int regex{0};
  unsigned int unsupportedOption{0};
  unsigned int unsupportedDomain{0};
  unsigned int nonAscii{0};
  unsigned int badfilter{0};
};

/*!
 * Kodi's content rules: a JSON array of rules in the content blocker format of WebKit, which
 * takes them as they are, limited to the keys and actions named next; ConvertAdblockFilters()
 * makes such rules.
 * - an action of block, ignore-previous-rules or css-display-none
 * - a trigger that holds url-filter and may hold url-filter-is-case-sensitive, resource-type,
 *   load-type and one of if-domain, unless-domain, if-top-url or unless-top-url
 */
struct ContentRules
{
  std::string json; //!< a JSON array of rules, one per line
  unsigned int count{0};
  ContentFilterStats stats;
};

/*!
 * \brief Convert a filter list in Adblock Plus syntax to content blocker rules. Network filters
 * become block rules, element hiding filters css-display-none rules; filters that the rules cannot
 * express are left out and counted.
 * \param progress called after each line with the lines done and their number
 */
ContentRules ConvertAdblockFilters(
    std::string_view text, const std::function<void(size_t done, size_t total)>& progress = {});

std::string FormatContentFilterStats(const ContentFilterStats& stats);

} // namespace KODI::WEB
