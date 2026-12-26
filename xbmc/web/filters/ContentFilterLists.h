/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/IAnnouncer.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class CHttpHeader;
class CSetting;
struct StringSettingOption;

namespace KODI::WEB
{

/*!
 * \brief The seconds a list says it stays valid for, from its "! Expires:" line, which names days
 * or hours; 0 when it names no usable period.
 */
int64_t ListExpiresSeconds(std::string_view list);

/*!
 * \brief The seconds a response stays fresh for by its caching headers, as RFC 9111 section 4.2
 * computes them for a private cache; 0 when they state none or ask to revalidate every use.
 */
int64_t HttpExpiresSeconds(const CHttpHeader& header);

/*!
 * \brief The seconds left before a stored copy of a list expires, measured between the Date headers
 * of the server's answers; 0 or less when it has expired or no usable expiry is known.
 */
int64_t ExpiresSecondsLeft(const std::string& publishedDate,
                           const std::string& fetchedDate,
                           int64_t expires);

/*!
 * \brief The shared content filter lists by name, with their URLs: those of
 * system/contentfilterlists.xml, which the advanced settings add to or replace by name.
 */
std::map<std::string, std::string> ConfiguredContentFilterLists();

//! The shared content filter lists as the options of a setting that names some of them.
void SettingOptionsContentFilterListsFiller(const std::shared_ptr<const CSetting>& setting,
                                            std::vector<StringSettingOption>& list,
                                            std::string& current);

enum class ContentFilterListState
{
  UNKNOWN, //!< no such list is configured
  FETCHING,
  FETCH_FAILED,
  PREPARING, //!< handed to the backend
  PREPARED,
  PREPARE_FAILED,
};

//! The shared list a web app still waits for and the message telling why, or one it cannot have
struct ContentFilterListWait
{
  std::string list;
  uint32_t message{0};
  bool failed{false};
};

//! \brief The first of \p lists that is being fetched or cannot be had, else the first being
//! prepared; none where every list is prepared
ContentFilterListWait NextContentFilterListWait(
    const std::vector<std::string>& lists,
    const std::function<ContentFilterListState(const std::string&)>& stateOf);

enum class ContentFilterListStage
{
  NONE,
  FETCH,
  CONVERT,
  COMPILE,
};

/*!
 * Units of work done in the stage of a list's way to the backend; total is 0 where the stage does
 * not know it.
 */
struct ContentFilterListProgress
{
  ContentFilterListStage stage{ContentFilterListStage::NONE};
  uint64_t done{0};
  uint64_t total{0};
};

/*!
 * \brief Keeps the shared content filter lists that views want in Kodi's profile, as Adblock Plus
 * filters and as the content rules converted from them, and hands the rules to the backend.
 *
 * A wanted list is handed over at once from the stored copy, if there is one, and then checked
 * against the server: a HEAD request compares the published ETag or Last-Modified date with the
 * stored one, and a newer list is fetched, converted and handed over. A list is checked again when
 * the period of its "! Expires:" line, or without one the period the server's caching headers
 * state, has passed on the uptime clock. A list that states no period is checked again when a view
 * that uses it starts. A fetch that fails is tried again when a view wants the list again.
 */
class CContentFilterLists : private CThread, private ANNOUNCEMENT::IAnnouncer
{
public:
  //! Hands the rules of a list to the backend, see IWebBackend::SetContentFilterList().
  using HandOver = std::function<void(const std::string& name, const std::string& file)>;

  /*!
   * \param lists name and URL of each list views may want
   * \param directory where the lists are kept
   * \param changed set whenever the state of a list changes
   */
  CContentFilterLists(std::map<std::string, std::string> lists,
                      std::string directory,
                      HandOver handOver,
                      CEvent& changed);
  ~CContentFilterLists() override;

  //! Remove the files of lists no longer configured.
  void RemoveUnconfigured();

  //! A view wants the list; any thread.
  void Want(const std::string& name);

  //! A view that uses the list starts: a list that states no period is checked against the server
  //! by a conditional request, while views keep the rules handed before; any thread.
  void Revalidate(const std::string& name);

  ContentFilterListState GetState(const std::string& name) const;

  ContentFilterListProgress GetProgress(const std::string& name) const;

  //! See IWebBackendObserver::OnContentFilterListPrepared().
  void OnPrepared(const std::string& name, bool prepared);

  //! See IWebBackendObserver::OnContentFilterListCompiling().
  void OnCompiling(const std::string& name, uint64_t done, uint64_t total);

protected:
  enum class Result
  {
    FAILED,
    UNCHANGED,
    UPDATED,
  };

  struct FetchResult
  {
    Result result{Result::FAILED};
    //! The period after which the list is checked again, 0 for none.
    std::chrono::seconds recheck{0};
    //! The stored list has an ETag or Last-Modified date, which a conditional request can check.
    bool conditional{false};
  };

  //! Fetch the list unless the stored copy is current, and store it; on the thread of the lists.
  virtual FetchResult Fetch(const std::string& name, const std::string& url);

  //! Store a fetched list with the server's answer; false if it cannot be stored.
  bool StoreList(const std::string& name, const std::string& list, const std::string& meta);

  //! End the thread of the lists; a class that overrides Fetch() calls it in its destructor.
  void EndFetching();

  //! Report how far a stage of the list has got, or with ContentFilterListStage::NONE that it ended.
  void SetProgress(const std::string& name, const ContentFilterListProgress& progress);

  std::string PathOf(const std::string& name, const char* extension) const;

private:
  void Process() override;
  void OnSystemEvent(const ANNOUNCEMENT::SystemEvent& event) override;

  void HandStored();
  void CheckDue();
  bool Convert(const std::string& name);
  void HandConverted(const std::string& name);
  void Hand(const std::string& name);
  void SetChanged();
  void WaitForWork();

  const std::map<std::string, std::string> m_lists;
  const std::string m_directory;
  const HandOver m_handOver;
  CEvent& m_changed;
  CEvent m_wake;

  mutable CCriticalSection m_critSection;
  std::set<std::string> m_wanted;
  std::set<std::string> m_toCheck;
  std::set<std::string> m_handed;
  std::set<std::string> m_fetchFailed;
  std::set<std::string> m_prepared;
  std::set<std::string> m_prepareFailed;
  std::map<std::string, ContentFilterListProgress> m_progress;
  //! When a list is checked again, on the uptime clock
  std::map<std::string, std::chrono::nanoseconds> m_rechecks;
  //! Lists checked again when a view that uses them starts
  std::set<std::string> m_revalidate;
};

} // namespace KODI::WEB
