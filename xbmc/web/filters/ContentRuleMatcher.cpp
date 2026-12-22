/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ContentRuleMatcher.h"

#include "utils/RegExp.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

#include <nlohmann/json.hpp>

using namespace KODI::WEB;

namespace
{
//! the start of a url-filter that the converter makes of "||host"
constexpr std::string_view HOST_ANCHOR = "^[^:]+://+([^:/]+\\.)?";
//! what the converter makes of "^"
constexpr std::string_view SEPARATOR = "[^-.%a-zA-Z0-9_]";
constexpr std::string_view ANY = ".*";

enum class Action : uint8_t
{
  NONE,
  BLOCK,
  IGNORE_PREVIOUS,
  HIDE,
};

enum class Condition : uint8_t
{
  NONE,
  IF_DOMAIN,
  UNLESS_DOMAIN,
  IF_TOP_URL,
  UNLESS_TOP_URL,
};

enum LoadType : uint8_t
{
  LOAD_FIRST_PARTY = 1 << 0,
  LOAD_THIRD_PARTY = 1 << 1,
};

struct TypeName
{
  std::string_view name;
  uint32_t types;
};

// readResourceType() in WebKit's ResourceLoadInfo.cpp
constexpr std::array<TypeName, 16> RESOURCE_TYPES = {{
    {"document", RESOURCE_TOP_DOCUMENT | RESOURCE_CHILD_DOCUMENT},
    {"top-document", RESOURCE_TOP_DOCUMENT},
    {"child-document", RESOURCE_CHILD_DOCUMENT},
    {"image", RESOURCE_IMAGE},
    {"style-sheet", RESOURCE_STYLE_SHEET},
    {"script", RESOURCE_SCRIPT},
    {"font", RESOURCE_FONT},
    {"raw", RESOURCE_FETCH | RESOURCE_WEBSOCKET | RESOURCE_OTHER | RESOURCE_PING},
    {"websocket", RESOURCE_WEBSOCKET},
    {"fetch", RESOURCE_FETCH},
    {"other", RESOURCE_OTHER | RESOURCE_PING | RESOURCE_CSP_REPORT},
    {"svg-document", RESOURCE_SVG_DOCUMENT},
    {"media", RESOURCE_MEDIA},
    {"popup", RESOURCE_POPUP},
    {"ping", RESOURCE_PING},
    {"csp-report", RESOURCE_CSP_REPORT},
}};

struct Extensions
{
  std::array<std::string_view, 16> extensions;
  uint32_t types;
};

constexpr std::array<Extensions, 5> EXTENSION_TYPES = {{
    {{"js", "mjs"}, RESOURCE_SCRIPT},
    {{"css"}, RESOURCE_STYLE_SHEET},
    {{"png", "jpg", "jpeg", "gif", "webp", "avif", "svg", "ico", "bmp"}, RESOURCE_IMAGE},
    {{"woff", "woff2", "ttf", "otf", "eot"}, RESOURCE_FONT},
    {{"mp4", "m4s", "m4a", "m4v", "webm", "mp3", "aac", "ogg", "oga", "ogv", "opus", "wav", "ts",
      "m3u8", "mpd", "vtt"},
     RESOURCE_MEDIA},
}};

//! labels under a country's top level domain that are public suffixes themselves, as "co.uk"
constexpr std::array<std::string_view, 23> ORGANISATION_LABELS = {
    "ac", "co",  "com", "ed",  "edu", "go",  "gob", "gouv", "gov",    "gv",  "lg", "ltd",
    "me", "mil", "ne",  "net", "nhs", "nic", "or",  "org",  "police", "plc", "sch"};

bool IsAsciiAlnum(char c)
{
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

char AsciiLower(char c)
{
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string AsciiLower(std::string_view text)
{
  std::string lower(text);
  std::ranges::transform(lower, lower.begin(), [](char c) { return AsciiLower(c); });
  return lower;
}

bool IsOrganisationLabel(std::string_view label)
{
  return std::ranges::find(ORGANISATION_LABELS, label) != ORGANISATION_LABELS.end();
}

std::string HostOf(std::string_view url)
{
  const size_t scheme = url.find("://");
  if (scheme == std::string_view::npos)
    return {};
  url.remove_prefix(scheme + 3);
  url = url.substr(0, url.find_first_of("/?#"));
  const size_t userinfo = url.rfind('@');
  if (userinfo != std::string_view::npos)
    url.remove_prefix(userinfo + 1);
  if (url.starts_with('['))
    return AsciiLower(url.substr(0, url.find(']') + 1));
  return AsciiLower(url.substr(0, url.find(':')));
}

//! The host and its parent domains, from the longest.
std::vector<std::string_view> DomainsOf(std::string_view host)
{
  std::vector<std::string_view> domains;
  while (!host.empty())
  {
    domains.push_back(host);
    const size_t dot = host.find('.');
    if (dot == std::string_view::npos)
      break;
    host.remove_prefix(dot + 1);
  }
  return domains;
}

//! A domain of if-domain or unless-domain: "*" in front takes its subdomains too.
bool DomainMatches(std::string_view domain, std::string_view host)
{
  if (!domain.starts_with('*'))
    return host == domain;
  domain.remove_prefix(1);
  return host == domain || (host.size() > domain.size() && host.ends_with(domain) &&
                            host[host.size() - domain.size() - 1] == '.');
}

/*!
 * The host a url-filter of the converter's "||host" form is anchored at, where the host cannot be
 * longer: only loads from it or its subdomains can match.
 */
std::optional<std::string> AnchoredHost(std::string_view filter)
{
  if (!filter.starts_with(HOST_ANCHOR))
    return {};
  filter.remove_prefix(HOST_ANCHOR.size());

  std::string host;
  while (!filter.empty())
  {
    if (filter.starts_with("\\."))
    {
      host += '.';
      filter.remove_prefix(2);
    }
    else if (IsAsciiAlnum(filter.front()) || filter.front() == '-' || filter.front() == '_')
    {
      host += AsciiLower(filter.front());
      filter.remove_prefix(1);
    }
    else
      break;
  }

  if (host.empty() || filter.empty())
    return {};
  if (filter.starts_with(SEPARATOR) || filter.front() == '/' || filter.front() == ':' ||
      filter.front() == '$')
    return host;
  return {};
}

bool IsQuantifier(char c)
{
  return c == '*' || c == '+' || c == '?' || c == '{';
}

//! The end of a character class, a group or a count that starts at \p start.
size_t SkipBracketed(std::string_view filter, size_t start)
{
  const char open = filter[start];
  const char close = open == '[' ? ']' : open == '(' ? ')' : '}';
  int depth = 0;
  for (size_t i = start; i < filter.size(); ++i)
  {
    if (filter[i] == '\\')
      ++i;
    else if (open == '(' && filter[i] == '[')
      i = SkipBracketed(filter, i);
    else if (filter[i] == open)
      ++depth;
    else if (filter[i] == close && --depth == 0)
      return i;
  }
  return filter.size();
}

/*!
 * The longest run of characters every URL the filter matches contains; empty if there is none or
 * the filter has alternatives.
 */
std::string LongestLiteral(std::string_view filter)
{
  std::string longest;
  std::string run;
  const auto endRun = [&longest, &run]
  {
    if (run.size() > longest.size())
      longest = run;
    run.clear();
  };

  for (size_t i = 0; i < filter.size(); ++i)
  {
    const char c = filter[i];
    if (c == '|')
      return {};
    if (c == '[' || c == '(' || c == '{')
    {
      endRun();
      i = SkipBracketed(filter, i);
      continue;
    }

    const bool escaped = c == '\\' && i + 1 < filter.size();
    const size_t next = escaped ? i + 2 : i + 1;
    const bool optional = next < filter.size() && IsQuantifier(filter[next]);
    const char literal = escaped ? filter[i + 1] : c;
    if (optional || (escaped && IsAsciiAlnum(literal)) ||
        (!escaped && std::string_view(".^$*+?{}").find(c) != std::string_view::npos))
      endRun();
    else
      run += literal;
    i = next - 1;
  }
  endRun();
  return longest;
}

std::string_view ExtensionOf(std::string_view url)
{
  url = url.substr(0, url.find_first_of("?#"));
  const size_t scheme = url.find("://");
  if (scheme != std::string_view::npos)
  {
    const size_t path = url.find('/', scheme + 3);
    url.remove_prefix(path == std::string_view::npos ? url.size() : path);
  }
  url.remove_prefix(std::min(url.size(), url.rfind('/') + 1));
  const size_t dot = url.rfind('.');
  return dot == std::string_view::npos ? std::string_view() : url.substr(dot + 1);
}
} // namespace

struct CContentRuleMatcher::Rule
{
  Action action{Action::NONE};
  Condition condition{Condition::NONE};
  bool caseSensitive{false};
  bool topCaseSensitive{false};
  bool supported{true};
  uint8_t loadTypes{0};
  uint32_t types{0};
  std::string urlFilter;
  std::string selector;
  //! domains of if-domain and unless-domain, or expressions of if-top-url and unless-top-url
  std::vector<std::string> conditions;
  mutable std::unique_ptr<CRegExp> urlRegex;
  mutable std::vector<std::unique_ptr<CRegExp>> topRegexes;
};

struct CContentRuleMatcher::Index
{
  //! rules by the host their url-filter is anchored at
  std::unordered_map<std::string, std::vector<uint32_t>> hosts;
  //! rules by the longest literal of their url-filter, in lower case unless the rule is case
  //! sensitive
  std::vector<std::pair<std::string, uint32_t>> literals;
  //! rules that match any URL, by the domains of their if-domain
  std::unordered_map<std::string, std::vector<uint32_t>> topDomains;
  //! rules for every load
  std::vector<uint32_t> always;

  void Add(const Rule& rule, uint32_t index)
  {
    if (std::optional<std::string> host = AnchoredHost(rule.urlFilter))
    {
      hosts[*host].push_back(index);
      return;
    }

    const std::string literal = LongestLiteral(rule.urlFilter);
    if (!literal.empty())
    {
      literals.emplace_back(rule.caseSensitive ? literal : AsciiLower(literal), index);
      return;
    }

    if (rule.condition != Condition::IF_DOMAIN)
    {
      always.push_back(index);
      return;
    }
    for (const std::string& domain : rule.conditions)
      topDomains[domain.starts_with('*') ? domain.substr(1) : domain].push_back(index);
  }
};

/*!
 * A load with what the rules ask of it, worked out once.
 */
class CContentRuleMatcher::CRequest
{
public:
  explicit CRequest(const ContentLoad& load)
    : m_load(load),
      m_lowerUrl(AsciiLower(load.url)),
      m_host(HostOf(load.url)),
      m_topHost(HostOf(load.topUrl))
  {
  }

  const ContentLoad& Load() const { return m_load; }
  const std::string& LowerUrl() const { return m_lowerUrl; }
  const std::string& Host() const { return m_host; }
  const std::string& TopHost() const { return m_topHost; }

  uint8_t LoadType()
  {
    if (!m_loadType)
      m_loadType = ApproximateRegistrableDomain(m_host) == ApproximateRegistrableDomain(m_topHost)
                       ? LOAD_FIRST_PARTY
                       : LOAD_THIRD_PARTY;
    return *m_loadType;
  }

private:
  const ContentLoad& m_load;
  const std::string m_lowerUrl;
  const std::string m_host;
  const std::string m_topHost;
  std::optional<uint8_t> m_loadType;
};

namespace
{
using Rule = CContentRuleMatcher::Rule;

/*!
 * Reads the rules of a JSON array as WebKit's ContentExtensionParser.cpp does, keeping the keys
 * and actions the matcher knows.
 */
class CRulesReader : public nlohmann::json::json_sax_t
{
public:
  CRulesReader(std::vector<Rule>& rules, unsigned int& skipped) : m_rules(rules), m_skipped(skipped)
  {
  }

  bool null() override { return Value(); }
  bool binary(binary_t&) override { return Value(); }
  bool number_integer(number_integer_t) override { return Value(); }
  bool number_unsigned(number_unsigned_t) override { return Value(); }
  bool number_float(number_float_t, const string_t&) override { return Value(); }

  bool boolean(bool value) override
  {
    if (Top() == Level::TRIGGER && Key() == "url-filter-is-case-sensitive")
      m_rule.caseSensitive = value;
    else if (Top() == Level::TRIGGER && Key() == "top-url-filter-is-case-sensitive")
      m_rule.topCaseSensitive = value;
    return Value();
  }

  bool string(string_t& value) override
  {
    if (Top() == Level::TRIGGER)
      TriggerString(value);
    else if (Top() == Level::ACTION && Key() == "type")
      m_rule.action = ActionOf(value);
    else if (Top() == Level::ACTION && Key() == "selector")
      m_rule.selector = value;
    else if (Top() == Level::LIST)
      ListString(value);
    return Value();
  }

  bool start_object(std::size_t) override
  {
    if (Top() == Level::ARRAY)
    {
      m_rule = Rule();
      return Push(Level::RULE);
    }
    if (Top() == Level::RULE && Key() == "trigger")
      return Push(Level::TRIGGER);
    if (Top() == Level::RULE && Key() == "action")
      return Push(Level::ACTION);
    if (Top() == Level::NONE)
      return false;
    if (Top() == Level::TRIGGER)
      m_rule.supported = false;
    return Push(Level::SKIP);
  }

  bool key(string_t& key) override
  {
    m_levels.back().second = key;
    return true;
  }

  bool end_object() override
  {
    if (Top() == Level::RULE)
      EndRule();
    m_levels.pop_back();
    return true;
  }

  bool start_array(std::size_t) override
  {
    if (m_levels.empty())
      return Push(Level::ARRAY);
    if (Top() == Level::TRIGGER && StartList())
      return Push(Level::LIST);
    if (Top() == Level::ARRAY)
      return false;
    if (Top() == Level::TRIGGER)
      m_rule.supported = false;
    return Push(Level::SKIP);
  }

  bool end_array() override
  {
    m_levels.pop_back();
    return true;
  }

  bool parse_error(std::size_t, const std::string&, const nlohmann::json::exception&) override
  {
    return false;
  }

private:
  enum class Level
  {
    NONE,
    ARRAY,
    RULE,
    TRIGGER,
    ACTION,
    LIST,
    SKIP,
  };

  Level Top() const { return m_levels.empty() ? Level::NONE : m_levels.back().first; }

  const std::string& Key() const { return m_levels.back().second; }

  bool Push(Level level)
  {
    m_levels.emplace_back(level, std::string());
    return true;
  }

  //! WebKit rejects a list whose rules are not all objects.
  bool Value() const { return Top() != Level::ARRAY && Top() != Level::NONE; }

  static Action ActionOf(std::string_view type)
  {
    if (type == "block")
      return Action::BLOCK;
    if (type == "ignore-previous-rules")
      return Action::IGNORE_PREVIOUS;
    if (type == "css-display-none")
      return Action::HIDE;
    return Action::NONE;
  }

  void TriggerString(const std::string& value)
  {
    if (Key() == "url-filter")
      m_rule.urlFilter = value;
    else
      m_rule.supported = false;
  }

  bool SetCondition(Condition condition)
  {
    if (m_rule.condition != Condition::NONE)
      m_rule.supported = false;
    m_rule.condition = condition;
    return true;
  }

  bool StartList()
  {
    const std::string& key = Key();
    if (key == "resource-type" || key == "load-type")
      return true;
    if (key == "if-domain")
      return SetCondition(Condition::IF_DOMAIN);
    if (key == "unless-domain")
      return SetCondition(Condition::UNLESS_DOMAIN);
    if (key == "if-top-url")
      return SetCondition(Condition::IF_TOP_URL);
    if (key == "unless-top-url")
      return SetCondition(Condition::UNLESS_TOP_URL);
    return false;
  }

  void ListString(const std::string& value)
  {
    const std::string& key = m_levels[m_levels.size() - 2].second;
    if (key == "resource-type")
    {
      const auto type = std::ranges::find(RESOURCE_TYPES, value, &TypeName::name);
      if (type == RESOURCE_TYPES.end())
        m_rule.supported = false;
      else
        m_rule.types |= type->types;
    }
    else if (key == "load-type")
    {
      if (value == "first-party")
        m_rule.loadTypes |= LOAD_FIRST_PARTY;
      else if (value == "third-party")
        m_rule.loadTypes |= LOAD_THIRD_PARTY;
      else
        m_rule.supported = false;
    }
    else
      m_rule.conditions.push_back(value);
  }

  void EndRule()
  {
    const bool valid = m_rule.supported && !m_rule.urlFilter.empty() &&
                       m_rule.action != Action::NONE &&
                       (m_rule.action != Action::HIDE || !m_rule.selector.empty()) &&
                       (m_rule.condition == Condition::NONE || !m_rule.conditions.empty());
    if (valid)
      m_rules.push_back(std::move(m_rule));
    else
      m_skipped++;
  }

  std::vector<Rule>& m_rules;
  unsigned int& m_skipped;
  Rule m_rule;
  //! the levels of the document with the last key read on each
  std::vector<std::pair<Level, std::string>> m_levels;
};

bool RegexMatches(std::unique_ptr<CRegExp>& regex,
                  const std::string& expression,
                  bool caseSensitive,
                  const std::string& text)
{
  if (!regex)
  {
    regex = std::make_unique<CRegExp>(!caseSensitive, CRegExp::asciiOnly);
    regex->RegComp(expression, CRegExp::StudyWithJitComp);
  }
  return regex->RegFind(text) >= 0;
}
} // namespace

uint32_t KODI::WEB::GuessContentResourceTypes(bool mainFrame,
                                              std::string_view method,
                                              std::string_view accept,
                                              std::string_view url,
                                              bool range,
                                              bool ping)
{
  if (mainFrame)
    return RESOURCE_TOP_DOCUMENT;

  const std::string types = AsciiLower(accept);
  if (types.starts_with("text/html") || types.find("application/xhtml+xml") != std::string::npos)
    return RESOURCE_CHILD_DOCUMENT;
  if (types.starts_with("text/css"))
    return RESOURCE_STYLE_SHEET;
  if (types.starts_with("image/"))
    return RESOURCE_IMAGE;
  if (range)
    return RESOURCE_MEDIA;
  if (method != "GET" && method != "HEAD")
    return ping ? RESOURCE_PING : RESOURCE_FETCH;

  const std::string extension = AsciiLower(ExtensionOf(url));
  for (const Extensions& extensions : EXTENSION_TYPES)
  {
    if (!extension.empty() &&
        std::ranges::find(extensions.extensions, extension) != extensions.extensions.end())
      return extensions.types;
  }
  return RESOURCE_SCRIPT | RESOURCE_FETCH | RESOURCE_OTHER;
}

std::string KODI::WEB::ApproximateRegistrableDomain(std::string_view host)
{
  if (host.starts_with('[') ||
      std::ranges::all_of(host, [](char c) { return (c >= '0' && c <= '9') || c == '.'; }))
    return std::string(host);

  const std::vector<std::string_view> domains = DomainsOf(host);
  if (domains.size() <= 2)
    return std::string(host);

  const std::string_view topLevel = domains.back();
  const std::string_view second = domains[domains.size() - 2];
  const std::string_view label = second.substr(0, second.size() - topLevel.size() - 1);
  const bool organisation = topLevel.size() == 2 && IsOrganisationLabel(label);
  return std::string(domains[domains.size() - (organisation ? 3 : 2)]);
}

CContentRuleMatcher::CContentRuleMatcher() = default;
CContentRuleMatcher::~CContentRuleMatcher() = default;

bool CContentRuleMatcher::Load(std::string_view json)
{
  std::vector<Rule> rules;
  unsigned int skipped = 0;
  CRulesReader reader(rules, skipped);
  if (!nlohmann::json::sax_parse(json, &reader))
    return false;

  auto network = std::make_unique<Index>();
  auto cosmetic = std::make_unique<Index>();
  for (uint32_t i = 0; i < rules.size(); ++i)
  {
    if (rules[i].action != Action::HIDE)
      network->Add(rules[i], i);
    if (rules[i].action != Action::BLOCK)
      cosmetic->Add(rules[i], i);
  }

  std::unique_lock lock(m_critSection);
  m_rules = std::move(rules);
  m_network = std::move(network);
  m_cosmetic = std::move(cosmetic);
  m_skipped = skipped;
  return true;
}

unsigned int CContentRuleMatcher::Count() const
{
  std::unique_lock lock(m_critSection);
  return static_cast<unsigned int>(m_rules.size());
}

std::vector<uint32_t> CContentRuleMatcher::Candidates(const Index& index,
                                                      const CRequest& request) const
{
  std::vector<uint32_t> candidates = index.always;
  for (const std::string_view domain : DomainsOf(request.Host()))
  {
    const auto rules = index.hosts.find(std::string(domain));
    if (rules != index.hosts.end())
      candidates.insert(candidates.end(), rules->second.begin(), rules->second.end());
  }
  for (const std::string_view domain : DomainsOf(request.TopHost()))
  {
    const auto rules = index.topDomains.find(std::string(domain));
    if (rules != index.topDomains.end())
      candidates.insert(candidates.end(), rules->second.begin(), rules->second.end());
  }
  for (const auto& [literal, rule] : index.literals)
  {
    const std::string& url = m_rules[rule].caseSensitive ? request.Load().url : request.LowerUrl();
    if (url.find(literal) != std::string::npos)
      candidates.push_back(rule);
  }

  std::ranges::sort(candidates);
  candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
  return candidates;
}

bool CContentRuleMatcher::Matches(const Rule& rule, CRequest& request) const
{
  if (rule.types != 0 && (rule.types & request.Load().types) == 0)
    return false;
  if (rule.loadTypes != 0 && (rule.loadTypes & request.LoadType()) == 0)
    return false;

  switch (rule.condition)
  {
    case Condition::IF_DOMAIN:
    case Condition::UNLESS_DOMAIN:
    {
      const bool any = std::ranges::any_of(rule.conditions, [&request](const std::string& domain)
                                           { return DomainMatches(domain, request.TopHost()); });
      if (any != (rule.condition == Condition::IF_DOMAIN))
        return false;
      break;
    }
    case Condition::IF_TOP_URL:
    case Condition::UNLESS_TOP_URL:
    {
      rule.topRegexes.resize(rule.conditions.size());
      bool any = false;
      for (size_t i = 0; i < rule.conditions.size() && !any; ++i)
        any = RegexMatches(rule.topRegexes[i], rule.conditions[i], rule.topCaseSensitive,
                           request.Load().topUrl);
      if (any != (rule.condition == Condition::IF_TOP_URL))
        return false;
      break;
    }
    case Condition::NONE:
      break;
  }

  return rule.urlFilter == ANY ||
         RegexMatches(rule.urlRegex, rule.urlFilter, rule.caseSensitive, request.Load().url);
}

bool CContentRuleMatcher::Blocks(const ContentLoad& load) const
{
  std::unique_lock lock(m_critSection);
  if (!m_network)
    return false;

  CRequest request(load);
  const std::vector<uint32_t> candidates = Candidates(*m_network, request);
  // the last rule that matches decides: an ignore-previous-rules cancels the blocks before it
  for (auto index = candidates.rbegin(); index != candidates.rend(); ++index)
  {
    if (Matches(m_rules[*index], request))
      return m_rules[*index].action == Action::BLOCK;
  }
  return false;
}

std::vector<std::string> CContentRuleMatcher::HiddenSelectors(const ContentLoad& load) const
{
  std::unique_lock lock(m_critSection);
  std::vector<std::string> selectors;
  if (!m_cosmetic)
    return selectors;

  CRequest request(load);
  const std::vector<uint32_t> candidates = Candidates(*m_cosmetic, request);
  for (auto index = candidates.rbegin(); index != candidates.rend(); ++index)
  {
    const Rule& rule = m_rules[*index];
    if (!Matches(rule, request))
      continue;
    if (rule.action == Action::IGNORE_PREVIOUS)
      break;
    selectors.push_back(rule.selector);
  }
  std::ranges::reverse(selectors);
  return selectors;
}
