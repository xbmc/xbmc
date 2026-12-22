/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ContentFilterViews.h"

#include "filesystem/File.h"
#include "utils/log.h"
#include "web/filters/ContentRuleMatcher.h"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <utility>

using namespace KODI::WEB;

namespace
{
std::shared_ptr<const CContentRuleMatcher> MatcherOf(std::string_view rules)
{
  auto matcher = std::make_shared<CContentRuleMatcher>();
  if (!matcher->Load(rules))
    return {};
  return matcher;
}

std::shared_ptr<const CContentRuleMatcher> MatcherOfFile(const std::string& file)
{
  std::vector<uint8_t> rules;
  if (XFILE::CFile().LoadFile(file, rules) <= 0)
    return {};
  return MatcherOf({reinterpret_cast<const char*>(rules.data()), rules.size()});
}
} // namespace

CContentFilterViews::CContentFilterViews() = default;
CContentFilterViews::~CContentFilterViews() = default;

bool CContentFilterViews::SetList(const std::string& name,
                                  const std::string& file,
                                  std::vector<WebViewId>& created)
{
  std::shared_ptr<const CContentRuleMatcher> matcher;
  if (!file.empty())
  {
    matcher = MatcherOfFile(file);
    if (matcher)
      CLog::Log(LOGINFO, "CContentFilterViews: content filter list {}: {} rules, {} left out", name,
                matcher->Count(), matcher->Skipped());
    else
      CLog::Log(LOGERROR, "CContentFilterViews: the rules of content filter list {} cannot be read",
                name);
  }

  std::unique_lock lock(m_section);
  if (file.empty())
    m_lists.erase(name);
  else if (matcher)
    m_lists[name] = std::move(matcher);
  m_listsSet.insert(name);

  for (auto& [view, state] : m_views)
  {
    if (state.waiting && !WaitsForLists(state))
    {
      state.waiting = false;
      created.push_back(view);
    }
  }
  return m_lists.contains(name);
}

bool CContentFilterViews::AddView(WebViewId view, const WebViewSetup& setup)
{
  View state;
  state.lists = setup.contentFilterLists;
  bool read = true;
  for (const WebContentFilter& filter : setup.contentFilters)
  {
    std::shared_ptr<const CContentRuleMatcher> matcher = MatcherOf(filter.rules);
    if (matcher)
      state.filters.push_back(std::move(matcher));
    else
    {
      CLog::Log(LOGERROR, "CContentFilterViews: view {}: content filter {} cannot be read", view,
                filter.name);
      read = false;
    }
  }

  std::unique_lock lock(m_section);
  m_views[view] = std::move(state);
  return read;
}

void CContentFilterViews::RemoveView(WebViewId view)
{
  std::unique_lock lock(m_section);
  m_views.erase(view);
}

void CContentFilterViews::RemoveViews()
{
  std::unique_lock lock(m_section);
  m_views.clear();
}

bool CContentFilterViews::Created(WebViewId view)
{
  std::unique_lock lock(m_section);
  const auto state = m_views.find(view);
  if (state == m_views.end() || !WaitsForLists(state->second))
    return true;

  state->second.waiting = true;
  return false;
}

bool CContentFilterViews::WaitsForLists(const View& view) const
{
  return std::ranges::any_of(view.lists, [this](const std::string& list)
                             { return !m_listsSet.contains(list); });
}

bool CContentFilterViews::HasFilters(WebViewId view) const
{
  std::shared_lock lock(m_section);
  const auto state = m_views.find(view);
  return state != m_views.end() && (!state->second.lists.empty() || !state->second.filters.empty());
}

CContentFilterViews::Matchers CContentFilterViews::MatchersOf(WebViewId view) const
{
  std::shared_lock lock(m_section);
  Matchers matchers;
  const auto state = m_views.find(view);
  if (state == m_views.end())
    return matchers;

  for (const std::string& name : state->second.lists)
  {
    const auto list = m_lists.find(name);
    if (list != m_lists.end())
      matchers.push_back(list->second);
  }
  matchers.insert(matchers.end(), state->second.filters.begin(), state->second.filters.end());
  return matchers;
}

bool CContentFilterViews::Blocks(WebViewId view, const ContentLoad& load) const
{
  return std::ranges::any_of(MatchersOf(view),
                             [&load](const auto& matcher) { return matcher->Blocks(load); });
}

std::string CContentFilterViews::HiddenStyle(WebViewId view, const ContentLoad& load) const
{
  std::string style;
  for (const auto& matcher : MatchersOf(view))
  {
    // one rule per selector, as one the engine cannot parse drops the whole rule
    for (const std::string& selector : matcher->HiddenSelectors(load))
      style.append(selector).append("{display:none!important}\n");
  }
  return style;
}
