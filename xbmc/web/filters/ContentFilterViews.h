/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/SharedSection.h"
#include "web/WebTypes.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace KODI::WEB
{

class CContentRuleMatcher;
struct ContentLoad;

/*!
 * \brief The content rules of the views of a backend whose engine asks for each load and has no
 * content blocker of its own: the shared lists by name and the filters of each view. A view uses
 * the rules a shared list has when the load is asked for, so a newer generation of a list applies
 * to the views open. Every method may be called on any thread.
 */
class CContentFilterViews
{
public:
  CContentFilterViews();
  ~CContentFilterViews();

  /*!
   * \brief Take the rules of a shared list, see IWebBackend::SetContentFilterList().
   * \param file the rules, empty to drop the list
   * \param created views that waited for the list's rules and are no longer waiting, see Created()
   * \return the list has rules, those of the file or, if the file cannot be read, those taken last
   */
  bool SetList(const std::string& name, const std::string& file, std::vector<WebViewId>& created);

  //! A view of the setup's filters and lists; false if a filter of its own cannot be read.
  bool AddView(WebViewId view, const WebViewSetup& setup);

  void RemoveView(WebViewId view);

  //! Forget every view, as when the engine ended.
  void RemoveViews();

  /*!
   * \brief The engine created the view.
   * \return the view may be reported created; false while it names a shared list whose rules
   * were never set, and SetList() reports it once they are
   */
  bool Created(WebViewId view);

  bool HasFilters(WebViewId view) const;

  bool Blocks(WebViewId view, const ContentLoad& load) const;

  //! A style sheet that hides the elements the view's rules hide in a document, empty for none.
  std::string HiddenStyle(WebViewId view, const ContentLoad& load) const;

private:
  using Matchers = std::vector<std::shared_ptr<const CContentRuleMatcher>>;

  struct View
  {
    std::vector<std::string> lists;
    Matchers filters;
    bool waiting{false};
  };

  Matchers MatchersOf(WebViewId view) const;
  bool WaitsForLists(const View& view) const;

  mutable CSharedSection m_section;
  std::map<std::string, std::shared_ptr<const CContentRuleMatcher>> m_lists;
  //! lists whose rules were set once, even if they could not be read
  std::set<std::string> m_listsSet;
  std::map<WebViewId, View> m_views;
};

} // namespace KODI::WEB
