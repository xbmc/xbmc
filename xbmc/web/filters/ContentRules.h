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

//! maxRuleCount in WebKit's ContentExtensionParser.cpp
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
 * Content blocker rules, as WebKit's WKContentRuleListStore and WebKitUserContentFilterStore
 * compile them.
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
