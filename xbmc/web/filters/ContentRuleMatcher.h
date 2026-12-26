/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WEB
{

/*!
 * The types of a load, as the "resource-type" of a content rule names them.
 */
enum ContentResourceType : uint32_t
{
  RESOURCE_TOP_DOCUMENT = 1 << 0,
  RESOURCE_CHILD_DOCUMENT = 1 << 1,
  RESOURCE_IMAGE = 1 << 2,
  RESOURCE_STYLE_SHEET = 1 << 3,
  RESOURCE_SCRIPT = 1 << 4,
  RESOURCE_FONT = 1 << 5,
  RESOURCE_MEDIA = 1 << 6,
  RESOURCE_FETCH = 1 << 7,
  RESOURCE_WEBSOCKET = 1 << 8,
  RESOURCE_PING = 1 << 9,
  RESOURCE_OTHER = 1 << 10,
  RESOURCE_SVG_DOCUMENT = 1 << 11,
  RESOURCE_POPUP = 1 << 12,
  RESOURCE_CSP_REPORT = 1 << 13,
};

/*!
 * A load a page makes.
 */
struct ContentLoad
{
  std::string url;
  //! The URL of the document of the main frame; for the load of that document its own.
  std::string topUrl;
  //! The ContentResourceType values the load may have: an engine that does not tell the type of a
  //! load names every type it may be.
  uint32_t types{0};
};

/*!
 * \brief The types a load may have, for an engine that tells only the request: from the Accept
 * header the engine sends for documents, style sheets and images, else from the method, as a
 * request that sends something is a fetch, or a ping where it says so, else from the extension of
 * the URL's path, else any type a script or a fetch has. These are the types WebKit gives the same
 * loads, but for a beacon, which nothing tells from a fetch with keepalive and so is a fetch here.
 * \param mainFrame the load of the main frame's document
 * \param method the request's method
 * \param range the request asks for a range, as media elements do
 * \param ping the request says it is a hyperlink's ping, by the Content-Type text/ping or a
 * Ping-From or Ping-To header
 */
uint32_t GuessContentResourceTypes(bool mainFrame,
                                   std::string_view method,
                                   std::string_view accept,
                                   std::string_view url,
                                   bool range,
                                   bool ping);

/*!
 * \brief The registrable domain of a host, the part a site's own hosts share, for telling a
 * site's own loads from those of others. Without the Public Suffix List this is its approximation
 * for the common suffixes: the last two labels, or three where the second last is one of the
 * labels that countries put under their top level domain for organisations, such as "co.uk".
 */
std::string ApproximateRegistrableDomain(std::string_view host);

/*!
 * \brief Decides on loads as a content blocker of WebKit decides with the same rules: block,
 * ignore-previous-rules and css-display-none actions, triggers with url-filter,
 * url-filter-is-case-sensitive, resource-type, load-type and one condition of if-domain,
 * unless-domain, if-top-url or unless-top-url. Of the rules that match a load the last
 * ignore-previous-rules cancels those before it. Rules with other keys or actions are left out.
 * Every method may be called on any thread.
 */
class CContentRuleMatcher
{
public:
  CContentRuleMatcher();
  ~CContentRuleMatcher();

  //! False if the text is no JSON array of rules.
  bool Load(std::string_view json);

  unsigned int Count() const;

  //! Rules left out, as their keys or actions are not known.
  unsigned int Skipped() const { return m_skipped; }

  bool Blocks(const ContentLoad& load) const;

  /*!
   * \brief The selectors of the elements to hide in a document.
   * \param load the load of the document, of type RESOURCE_TOP_DOCUMENT or RESOURCE_CHILD_DOCUMENT
   */
  std::vector<std::string> HiddenSelectors(const ContentLoad& load) const;

  struct Rule;
  struct Index;
  class CRequest;

private:
  bool Matches(const Rule& rule, CRequest& request) const;
  std::vector<uint32_t> Candidates(const Index& index, const CRequest& request) const;

  std::vector<Rule> m_rules;
  std::unique_ptr<Index> m_network;
  std::unique_ptr<Index> m_cosmetic;
  unsigned int m_skipped{0};
  //! url-filter and if-top-url expressions are compiled when a load first needs them
  mutable CCriticalSection m_critSection;
};

} // namespace KODI::WEB
