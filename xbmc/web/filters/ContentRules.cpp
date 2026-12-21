/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ContentRules.h"

#include "utils/RegExp.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/format.h>

using namespace KODI::WEB;

namespace
{
constexpr std::string_view HOST_ANCHOR = "^[^:]+://+([^:/]+\\.)?";
constexpr std::string_view SEPARATOR = "[^-.%a-zA-Z0-9_]";
constexpr std::string_view REGEX_SPECIAL = ".+?()[]{}\\$|";
constexpr std::string_view HOST_PUNCTUATION = ".-_:";

constexpr std::array<std::string_view, 11> DEFAULT_TYPES = {
    "child-document", "image",     "style-sheet", "script", "font",        "media",
    "fetch",          "websocket", "ping",        "other",  "svg-document"};

struct TypeOption
{
  std::string_view option;
  std::string_view type;
};

constexpr std::array<TypeOption, 16> TYPE_OPTIONS = {{
    {"script", "script"},
    {"image", "image"},
    {"stylesheet", "style-sheet"},
    {"css", "style-sheet"},
    {"font", "font"},
    {"media", "media"},
    {"object", "other"},
    {"xmlhttprequest", "fetch"},
    {"xhr", "fetch"},
    {"subdocument", "child-document"},
    {"frame", "child-document"},
    {"websocket", "websocket"},
    {"ping", "ping"},
    {"beacon", "ping"},
    {"other", "other"},
    {"popup", "popup"},
}};

constexpr const char* PROCEDURAL_PATTERN =
    ":(has-text|matches-css|matches-css-before|matches-css-after|"
    "matches-path|matches-attr|matches-prop|matches-media|"
    "min-text-length|upward|xpath|remove|remove-attr|remove-class|style|"
    "watch-attr|others|contains|if|if-not|nth-ancestor|-abp-[a-z-]+)\\(";

constexpr const char* COSMETIC_PATTERN = "^([a-zA-Z0-9.,~*_-]*)(#@?[?$%]?[?]?#)(.*)$";

constexpr std::string_view BADFILTER = "badfilter";
constexpr std::string_view BADFILTER_MIDDLE = ",badfilter,";

using Strings = std::vector<std::string>;

struct DomainLists
{
  Strings include;
  Strings exclude;
  unsigned int dropped{0};
};

struct FilterOptions
{
  bool caseSensitive{false};
  bool important{false};
  bool document{false};
  bool elemhide{false};
  bool generichide{false};
  std::string_view loadType;
  std::optional<DomainLists> domains;
  Strings types; //!< empty for every type but the excluded ones
  Strings excludedTypes;
};

struct UrlPattern
{
  std::string re;
  //! the form for an address that ends where a separator stands in the filter
  std::optional<std::string> reEnd;
};

struct RuleSpec
{
  std::string_view urlFilter{".*"};
  const FilterOptions* opts{nullptr};
  const Strings* types{nullptr};
  std::string_view domainKey;
  const Strings* domains{nullptr};
  std::optional<std::string_view> topUrl;
  std::string_view action;
  std::optional<std::string_view> selector;
  std::optional<std::string_view> urlFilterEnd;
  std::optional<std::string_view> topUrlEnd;
};

struct SpecificEntry
{
  std::string selector;
  DomainLists lists;
};

struct ConvertState
{
  Strings block;
  Strings important;
  Strings exception;
  Strings documentException;
  Strings elemhide;
  Strings generichide;
  Strings generic;
  std::vector<SpecificEntry> specific;
  //! selectors of #@# filters: std::nullopt where they hold on every domain
  std::map<std::string, std::optional<Strings>, std::less<>> cosmeticExceptions;
  std::unordered_set<std::string> badfilters;
  CRegExp cosmeticRe{false, CRegExp::asciiOnly, COSMETIC_PATTERN, CRegExp::StudyWithJitComp};
  CRegExp proceduralRe{false, CRegExp::asciiOnly, PROCEDURAL_PATTERN, CRegExp::StudyWithJitComp};
  ContentFilterStats stats;
};

bool IsAsciiSpace(char c)
{
  return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool IsAsciiAlnum(char c)
{
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool IsDomainChar(char c)
{
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '-';
}

std::string_view Strip(std::string_view text)
{
  while (!text.empty() && IsAsciiSpace(text.front()))
    text.remove_prefix(1);
  while (!text.empty() && IsAsciiSpace(text.back()))
    text.remove_suffix(1);
  return text;
}

std::string AsciiLower(std::string_view text)
{
  std::string lower(text);
  std::ranges::transform(lower, lower.begin(),
                         [](char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; });
  return lower;
}

std::vector<std::string_view> Split(std::string_view text, char separator)
{
  std::vector<std::string_view> parts;
  for (;;)
  {
    const size_t end = text.find(separator);
    parts.push_back(text.substr(0, end));
    if (end == std::string_view::npos)
      return parts;
    text.remove_prefix(end + 1);
  }
}

void AppendString(std::string& out, std::string_view text)
{
  out += '"';
  for (const char c : text)
  {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\')
      out += '\\';
    if (byte < 0x20)
      out += fmt::format("\\u{:04x}", byte);
    else
      out += c;
  }
  out += '"';
}

void AppendArray(std::string& out, const Strings& items)
{
  out += '[';
  for (size_t i = 0; i < items.size(); ++i)
  {
    if (i > 0)
      out += ',';
    AppendString(out, items[i]);
  }
  out += ']';
}

bool Has(const Strings* items, std::string_view item)
{
  return items && std::ranges::find(*items, item) != items->end();
}

void AddUnique(Strings& items, std::string_view item)
{
  if (!Has(&items, item))
    items.emplace_back(item);
}

void AppendPatternChar(std::string& re, char c)
{
  if (c == '*')
    re += ".*";
  else if (c == '^')
    re += SEPARATOR;
  else if (REGEX_SPECIAL.find(c) != std::string_view::npos)
  {
    re += '\\';
    re += c;
  }
  else
    re += c;
}

// An address always goes on after its host, so ||host^ needs no end-of-address form.
bool IsHostPattern(std::string_view pattern, size_t n)
{
  if (!pattern.starts_with("||") || n < 4 || pattern[n - 1] != '^')
    return false;
  for (size_t i = 2; i < n - 1; ++i)
  {
    if (!IsAsciiAlnum(pattern[i]) && HOST_PUNCTUATION.find(pattern[i]) == std::string_view::npos)
      return false;
  }
  return true;
}

std::optional<UrlPattern> PatternRegex(std::string_view pattern)
{
  size_t n = pattern.size();
  bool end = false;
  size_t baseLength = 0;
  std::string re;
  size_t i = 0;

  if (pattern.starts_with("||"))
  {
    re += HOST_ANCHOR;
    i = 2;
  }
  else if (pattern.starts_with('|'))
  {
    re += '^';
    i = 1;
  }

  if (n > i && pattern[n - 1] == '|')
  {
    end = true;
    n--;
  }

  for (; i < n; ++i)
  {
    if (static_cast<unsigned char>(pattern[i]) > 127)
      return {};
    if (i == n - 1)
      baseLength = re.size();
    AppendPatternChar(re, pattern[i]);
  }

  UrlPattern url;
  if (!end && n > 0 && pattern[n - 1] == '^' && !IsHostPattern(pattern, n))
    url.reEnd = re.substr(0, baseLength) + "$";

  if (end)
    re += '$';
  if (re.empty())
    re = ".*";

  url.re = std::move(re);
  return url;
}

std::optional<std::string> DomainEntry(std::string_view text)
{
  const std::string domain = AsciiLower(Strip(text));
  if (domain.empty() || !std::ranges::all_of(domain, IsDomainChar))
    return {};
  return "*" + domain;
}

DomainLists ParseDomainLists(std::string_view spec, char separator)
{
  DomainLists lists;
  for (const std::string_view part : Split(spec, separator))
  {
    const bool negated = part.starts_with('~');
    std::optional<std::string> entry = DomainEntry(part.substr(negated ? 1 : 0));
    if (!entry)
      lists.dropped++;
    else
      (negated ? lists.exclude : lists.include).push_back(std::move(*entry));
  }
  return lists;
}

bool ApplyTypeOption(FilterOptions& opts, std::string_view name, bool negated)
{
  Strings& target = negated ? opts.excludedTypes : opts.types;
  bool found = false;
  for (const TypeOption& option : TYPE_OPTIONS)
  {
    if (option.option != name)
      continue;
    target.emplace_back(option.type);
    found = true;
  }
  return found;
}

bool ApplyFlagOption(FilterOptions& opts, std::string_view name)
{
  if (name == "match-case")
    opts.caseSensitive = true;
  else if (name == "important")
    opts.important = true;
  else if (name == "document" || name == "doc")
    opts.document = true;
  else if (name == "elemhide" || name == "ehide")
    opts.elemhide = true;
  else if (name == "generichide" || name == "ghide")
    opts.generichide = true;
  else
    return false;
  return true;
}

bool ApplyOption(FilterOptions& opts, std::string_view option)
{
  const bool negated = option.starts_with('~');
  const std::string_view text = option.substr(negated ? 1 : 0);
  std::string name = AsciiLower(text);
  std::optional<std::string_view> value;
  const size_t equals = name.find('=');
  if (equals != std::string::npos)
  {
    value = text.substr(equals + 1);
    name.resize(equals);
  }

  if (name == "third-party" || name == "3p")
    opts.loadType = negated ? "first-party" : "third-party";
  else if (name == "first-party" || name == "1p")
    opts.loadType = negated ? "third-party" : "first-party";
  else if ((name == "domain" || name == "from") && value)
    opts.domains = ParseDomainLists(*value, '|');
  else if (!ApplyFlagOption(opts, name))
    return ApplyTypeOption(opts, name, negated);
  return true;
}

std::optional<FilterOptions> ParseOptions(std::string_view spec)
{
  FilterOptions opts;
  for (const std::string_view option : Split(spec, ','))
  {
    if (!ApplyOption(opts, option))
      return {};
  }
  return opts;
}

Strings TriggerTypes(const FilterOptions& opts)
{
  Strings types;
  if (!opts.types.empty())
  {
    for (const std::string& type : opts.types)
    {
      if (!Has(&opts.excludedTypes, type))
        AddUnique(types, type);
    }
    return types;
  }

  for (const std::string_view type : DEFAULT_TYPES)
  {
    if (!Has(&opts.excludedTypes, type))
      AddUnique(types, type);
  }
  return types;
}

std::string RuleJson(const RuleSpec& spec)
{
  std::string out = "{\"trigger\":{\"url-filter\":";
  AppendString(out, spec.urlFilter);
  if (spec.opts && spec.opts->caseSensitive)
    out += ",\"url-filter-is-case-sensitive\":true";
  if (spec.opts && !spec.opts->loadType.empty())
  {
    out += ",\"load-type\":[";
    AppendString(out, spec.opts->loadType);
    out += ']';
  }
  if (spec.types)
  {
    out += ",\"resource-type\":";
    AppendArray(out, *spec.types);
  }
  if (!spec.domainKey.empty())
  {
    out += fmt::format(",\"{}\":", spec.domainKey);
    AppendArray(out, *spec.domains);
  }
  if (spec.topUrl)
  {
    out += ",\"if-top-url\":[";
    AppendString(out, *spec.topUrl);
    if (spec.topUrlEnd)
    {
      out += ',';
      AppendString(out, *spec.topUrlEnd);
    }
    out += ']';
  }
  out += "},\"action\":{\"type\":";
  AppendString(out, spec.action);
  if (spec.selector)
  {
    out += ",\"selector\":";
    AppendString(out, *spec.selector);
  }
  out += "}}";
  return out;
}

void AddRules(Strings& out, const RuleSpec& spec)
{
  out.push_back(RuleJson(spec));
  if (!spec.urlFilterEnd)
    return;

  RuleSpec endSpec = spec;
  endSpec.urlFilter = *spec.urlFilterEnd;
  endSpec.urlFilterEnd.reset();
  out.push_back(RuleJson(endSpec));
}

//! false if the filter's domain option leaves no domain
bool SetDomainCondition(RuleSpec& spec, const FilterOptions& opts)
{
  const std::optional<DomainLists>& domains = opts.domains;
  if (domains && !domains->include.empty())
  {
    spec.domainKey = "if-domain";
    spec.domains = &domains->include;
  }
  else if (domains && !domains->exclude.empty())
  {
    spec.domainKey = "unless-domain";
    spec.domains = &domains->exclude;
  }
  else if (domains)
    return false;
  return true;
}

// A trigger takes one domain condition: excluded domains get their own rule.
void AddNetworkRules(Strings& out,
                     const UrlPattern& pattern,
                     const FilterOptions& opts,
                     std::string_view action)
{
  const Strings types = TriggerTypes(opts);
  if (types.empty())
    return;

  RuleSpec spec;
  spec.urlFilter = pattern.re;
  spec.opts = &opts;
  spec.types = &types;
  spec.action = action;
  if (pattern.reEnd)
    spec.urlFilterEnd = *pattern.reEnd;

  if (!SetDomainCondition(spec, opts))
    return;

  AddRules(out, spec);

  const std::optional<DomainLists>& domains = opts.domains;
  if (action != "block" || !domains || domains->include.empty() || domains->exclude.empty())
    return;

  spec.domainKey = "if-domain";
  spec.domains = &domains->exclude;
  spec.action = "ignore-previous-rules";
  AddRules(out, spec);
}

bool HasBadfilterSuffix(std::string_view line)
{
  const size_t n = line.size();
  return n > BADFILTER.size() && line.ends_with(BADFILTER) &&
         (line[n - BADFILTER.size() - 1] == '$' || line[n - BADFILTER.size() - 1] == ',');
}

bool IsBadfilterMarked(std::string_view line)
{
  return line.find(BADFILTER_MIDDLE) != std::string_view::npos || HasBadfilterSuffix(line);
}

std::string BadfilterKey(std::string_view line)
{
  std::string key(line);
  if (HasBadfilterSuffix(key))
    key.resize(key.size() - BADFILTER.size() - 1);

  const size_t middle = key.find(BADFILTER_MIDDLE);
  if (middle != std::string::npos)
    key.erase(middle, BADFILTER_MIDDLE.size() - 1);
  return key;
}

bool IsRegexPattern(std::string_view pattern)
{
  return pattern.size() >= 2 && pattern.front() == '/' && pattern.back() == '/';
}

void AddNetworkException(ConvertState& state, const UrlPattern& pattern, const FilterOptions& opts)
{
  RuleSpec spec;
  spec.action = "ignore-previous-rules";

  if (opts.document)
  {
    // the trigger's one condition is the page itself, which leaves none for the domains
    if (opts.domains)
    {
      state.stats.unsupportedOption++;
      return;
    }
    spec.topUrl = pattern.re;
    if (pattern.reEnd)
      spec.topUrlEnd = *pattern.reEnd;
    state.documentException.push_back(RuleJson(spec));
    state.stats.networkException++;
    return;
  }

  if (opts.elemhide || opts.generichide)
  {
    const Strings types = {"top-document", "child-document"};
    spec.urlFilter = pattern.re;
    if (pattern.reEnd)
      spec.urlFilterEnd = *pattern.reEnd;
    spec.opts = &opts;
    spec.types = &types;
    if (SetDomainCondition(spec, opts))
      AddRules(opts.elemhide ? state.elemhide : state.generichide, spec);
    state.stats.cosmeticException++;
    return;
  }

  AddNetworkRules(state.exception, pattern, opts, "ignore-previous-rules");
  state.stats.networkException++;
}

void AddNetworkBlock(ConvertState& state, const UrlPattern& pattern, FilterOptions& opts)
{
  if (opts.elemhide || opts.generichide)
  {
    state.stats.unsupportedOption++;
    return;
  }

  if (opts.document)
    opts.types.emplace_back("top-document");

  AddNetworkRules(opts.important ? state.important : state.block, pattern, opts, "block");
  state.stats.network++;
}

void ParseNetworkFilter(ConvertState& state, std::string_view line)
{
  const bool exception = line.starts_with("@@");
  const std::string_view body = line.substr(exception ? 2 : 0);

  std::optional<FilterOptions> opts;
  std::string_view pattern = body;
  const size_t dollar = body.rfind('$');
  if (dollar != std::string_view::npos && body.substr(dollar) != "$/")
  {
    opts = ParseOptions(body.substr(dollar + 1));
    pattern = body.substr(0, dollar);
  }
  else
    opts.emplace();

  if (!opts)
  {
    state.stats.unsupportedOption++;
    return;
  }

  if (opts->domains && opts->domains->dropped > 0 && opts->domains->include.empty() &&
      opts->domains->exclude.empty())
  {
    state.stats.unsupportedDomain++;
    return;
  }

  if (IsRegexPattern(pattern))
  {
    state.stats.regex++;
    return;
  }

  const std::optional<UrlPattern> url = PatternRegex(pattern);
  if (!url)
  {
    state.stats.nonAscii++;
    return;
  }

  if (exception)
    AddNetworkException(state, *url, *opts);
  else
    AddNetworkBlock(state, *url, *opts);
}

bool IsAscii(std::string_view text)
{
  return std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) <= 0x7f; });
}

void AddCosmeticException(ConvertState& state,
                          std::string_view domains,
                          std::string_view selector,
                          const DomainLists& lists)
{
  if (domains.empty())
  {
    state.cosmeticExceptions.insert_or_assign(std::string(selector), std::nullopt);
    return;
  }

  auto excluded = state.cosmeticExceptions.find(selector);
  if (excluded == state.cosmeticExceptions.end())
    excluded = state.cosmeticExceptions.emplace(std::string(selector), Strings()).first;
  else if (!excluded->second)
    return;

  excluded->second->insert(excluded->second->end(), lists.include.begin(), lists.include.end());
}

void ParseCosmeticFilter(ConvertState& state,
                         std::string_view domains,
                         std::string_view separator,
                         std::string_view selector)
{
  if (separator != "##" && separator != "#@#")
  {
    state.stats.extendedCosmetic++;
    return;
  }

  if (selector.starts_with("+js") || selector.starts_with('^') ||
      state.proceduralRe.RegFind(std::string(selector)) >= 0)
  {
    state.stats.extendedCosmetic++;
    return;
  }

  if (!IsAscii(selector))
  {
    state.stats.nonAscii++;
    return;
  }

  DomainLists lists = ParseDomainLists(domains, ',');

  if (separator == "#@#")
  {
    AddCosmeticException(state, domains, selector, lists);
    state.stats.cosmeticException++;
  }
  else if (domains.empty())
  {
    state.generic.emplace_back(selector);
    state.stats.cosmetic++;
  }
  else if (lists.include.empty() && lists.exclude.empty())
    state.stats.unsupportedDomain++;
  else
  {
    state.specific.push_back({std::string(selector), std::move(lists)});
    state.stats.cosmetic++;
  }
}

//! false if a #@# filter for every domain takes the selector back
bool CosmeticExclusions(const ConvertState& state,
                        std::string_view selector,
                        const Strings*& excluded)
{
  excluded = nullptr;
  const auto exception = state.cosmeticExceptions.find(selector);
  if (exception == state.cosmeticExceptions.end())
    return true;
  if (!exception->second)
    return false;
  excluded = &*exception->second;
  return true;
}

std::optional<std::string> GenericCosmeticRule(const ConvertState& state, std::string_view selector)
{
  const Strings* excluded;
  if (!CosmeticExclusions(state, selector, excluded))
    return {};

  RuleSpec spec;
  spec.action = "css-display-none";
  spec.selector = selector;
  if (!excluded || excluded->empty())
    return RuleJson(spec);

  Strings unique;
  for (const std::string& domain : *excluded)
    AddUnique(unique, domain);
  spec.domainKey = "unless-domain";
  spec.domains = &unique;
  return RuleJson(spec);
}

std::optional<std::string> SpecificCosmeticRule(const ConvertState& state,
                                                const SpecificEntry& entry)
{
  const Strings* excluded;
  if (!CosmeticExclusions(state, entry.selector, excluded))
    return {};

  RuleSpec spec;
  spec.action = "css-display-none";
  spec.selector = entry.selector;

  Strings include;
  for (const std::string& domain : entry.lists.include)
  {
    if (!Has(excluded, domain))
      include.push_back(domain);
  }

  if (!include.empty())
  {
    spec.domainKey = "if-domain";
    spec.domains = &include;
    return RuleJson(spec);
  }
  if (entry.lists.include.empty())
  {
    spec.domainKey = "unless-domain";
    spec.domains = &entry.lists.exclude;
    return RuleJson(spec);
  }
  return {};
}

void ClassifyLine(ConvertState& state, std::string_view line)
{
  if (line.empty() || line.front() == '!' || line.front() == '[')
    return;

  if (state.cosmeticRe.RegFind(std::string(line)) >= 0)
  {
    ParseCosmeticFilter(state, state.cosmeticRe.GetMatch(1), state.cosmeticRe.GetMatch(2),
                        state.cosmeticRe.GetMatch(3));
    return;
  }

  if (line.find("$$") != std::string_view::npos || line.find("$@$") != std::string_view::npos)
  {
    state.stats.extendedCosmetic++;
    return;
  }

  if (state.badfilters.contains(BadfilterKey(line)))
  {
    state.stats.badfilter++;
    return;
  }

  ParseNetworkFilter(state, line);
}

void AppendRules(std::vector<const std::string*>& rules, const Strings& items)
{
  for (const std::string& item : items)
    rules.push_back(&item);
}

// ignore-previous-rules cancels only earlier rules: this order is the ABP precedence
ContentRules Serialise(const ConvertState& state)
{
  Strings generic;
  Strings specific;
  for (const std::string& selector : state.generic)
  {
    if (std::optional<std::string> rule = GenericCosmeticRule(state, selector))
      generic.push_back(std::move(*rule));
  }
  for (const SpecificEntry& entry : state.specific)
  {
    if (std::optional<std::string> rule = SpecificCosmeticRule(state, entry))
      specific.push_back(std::move(*rule));
  }

  std::vector<const std::string*> rules;
  AppendRules(rules, generic);
  AppendRules(rules, state.generichide);
  AppendRules(rules, specific);
  AppendRules(rules, state.elemhide);
  AppendRules(rules, state.block);
  AppendRules(rules, state.exception);
  AppendRules(rules, state.important);
  AppendRules(rules, state.documentException);

  ContentRules result;
  result.json = "[";
  for (size_t i = 0; i < rules.size(); ++i)
  {
    result.json += i > 0 ? ",\n" : "\n";
    result.json += *rules[i];
  }
  result.json += "\n]\n";
  result.count = static_cast<unsigned int>(rules.size());
  result.stats = state.stats;
  return result;
}
} // namespace

ContentRules KODI::WEB::ConvertAdblockFilters(
    std::string_view text, const std::function<void(size_t done, size_t total)>& progress)
{
  text = text.substr(0, text.find('\0'));
  std::vector<std::string_view> lines;
  if (!text.empty())
    lines = Split(text, '\n');
  for (std::string_view& line : lines)
    line = Strip(line);

  ConvertState state;
  for (const std::string_view line : lines)
  {
    if (IsBadfilterMarked(line))
      state.badfilters.insert(BadfilterKey(line));
  }

  for (size_t i = 0; i < lines.size(); ++i)
  {
    ClassifyLine(state, lines[i]);
    if (progress)
      progress(i + 1, lines.size());
  }

  return Serialise(state);
}

std::string KODI::WEB::FormatContentFilterStats(const ContentFilterStats& stats)
{
  return fmt::format(
      "network {}, network exceptions {}, cosmetic {}, cosmetic exceptions {}; skipped: extended "
      "cosmetic {}, regex {}, unsupported option {}, unsupported domain {}, non-ASCII {}, "
      "badfilter {}",
      stats.network, stats.networkException, stats.cosmetic, stats.cosmeticException,
      stats.extendedCosmetic, stats.regex, stats.unsupportedOption, stats.unsupportedDomain,
      stats.nonAscii, stats.badfilter);
}
