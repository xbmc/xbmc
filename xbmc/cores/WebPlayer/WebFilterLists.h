/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <cstdint>
#include <ctime>
#include <map>
#include <set>
#include <string>

namespace KODI
{
namespace WEB
{

class IWebHost;

/*!
 * \brief The seconds a list says it stays valid for, from its "! Expires:"
 * line, which names days or hours; 0 when it names no usable period
 */
int64_t ListExpiresSeconds(const std::string& list);

/*!
 * \brief The seconds left before a stored list copy expires, measured
 * between the server's Date headers; 0 or less when it has expired or no
 * usable expiry is known
 */
int64_t ExpiresSecondsLeft(const std::string& publishedDate,
                           const std::string& fetchedDate,
                           const std::string& expires);

/*!
 * \brief Keeps the shared content filter lists named in
 * system/contentfilterlists.xml and the advanced settings
 * in the profile and hands them to the web client. The lists installed web
 * apps name are fetched in the background when Kodi starts, a list named
 * later when a web app first asks for it. Each list is checked again when
 * its stored copy is older than the period its "Expires" line states,
 * measured between the server's Date headers; a list without a usable
 * period, or whose fetch failed, is checked again every six hours. A HEAD
 * request compares the published ETag or Last-Modified date with the stored
 * one, and a newer list is fetched. The client is handed each list once a
 * run, and again when its content changes; a failed fetch is retried early
 * when the system clock is set.
 */
class CWebFilterLists : private CThread
{
public:
  enum class ListState
  {
    UNKNOWN,
    FETCHING,
    FETCH_FAILED,
    PREPARING,
    PREPARED,
    PREPARE_FAILED,
  };

  enum class Stage
  {
    NONE,
    FETCH,
    CONVERT,
    COMPILE,
  };

  /*!
   * \brief Units of work done in a stage of a list's way to the web client;
   * total is 0 when the stage does not know it
   */
  struct Progress
  {
    Stage stage{Stage::NONE};
    uint64_t done{0};
    uint64_t total{0};
  };

  /*!
   * \brief changed is set whenever a list's state or progress changes
   */
  CWebFilterLists(IWebHost& host, CEvent& changed);
  ~CWebFilterLists() override;

  void Start(const std::set<std::string>& used);

  /*!
   * \brief A web app asks for a list; one not yet known is fetched; any thread
   */
  void Want(const std::string& name);

  /*!
   * \brief How far a list is on its way to the web client; any thread
   */
  ListState State(const std::string& name) const;

  /*!
   * \brief How far the stage a list is in has got; any thread
   */
  Progress GetProgress(const std::string& name) const;

  /*!
   * \brief The web client has prepared a list, or cannot
   */
  void OnPrepared(const std::string& name, bool prepared);

  /*!
   * \brief The web client reports how far it has prepared a list
   */
  void OnProgress(const std::string& name, Stage stage, uint64_t done, uint64_t total);

  /*!
   * \brief The web client is gone; the next one prepares the lists again
   */
  void ClientGone();

protected:
  void Process() override;

private:
  enum class Wakeup
  {
    STOP,
    DUE,
    WANTED,
    CLOCK,
  };

  enum class Result
  {
    FAILED,
    UNCHANGED,
    UPDATED,
  };

  /*!
   * \brief The result of a fetch and the seconds until the list is checked
   * next
   */
  struct FetchResult
  {
    Result result{Result::FAILED};
    int64_t seconds{0};
  };

  void RemoveUnconfigured();
  bool Track(const std::string& name);
  bool FetchAll();
  FetchResult Fetch(const std::string& name, const std::string& url);
  void SetProgress(const std::string& name, const Progress& progress);
  bool Hand(const std::string& name);
  void ArmClockChange();
  void ArmDeadline();
  Wakeup Wait(bool retry);
  void Wake();

  IWebHost& m_host;
  CEvent& m_changed;
  std::map<std::string, std::string> m_lists;
  std::string m_dir;
  int m_wakeFd{-1};
  int m_clockFd{-1};
  int m_deadlineFd{-1};
  mutable CCriticalSection m_lock;
  std::set<std::string> m_wanted;
  std::set<std::string> m_pending;
  std::set<std::string> m_handed;
  std::set<std::string> m_fetchFailed;
  std::set<std::string> m_prepared;
  std::set<std::string> m_prepareFailed;
  std::map<std::string, Progress> m_progress;
  std::map<std::string, struct timespec> m_deadlines;
  bool m_started{false};
};

} // namespace WEB
} // namespace KODI
