/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebFilterLists.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "IWebHost.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "WebPlayerDefs.h"
#include "XBDateTime.h"
#include "filesystem/CurlFile.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"

#include <chrono>
#include <ctime>
#include <limits>
#include <mutex>
#include <sstream>
#include <vector>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

using namespace KODI::WEB;

namespace
{

constexpr const char* LIST_DIR = "special://profile/webdata/filterlists/";
constexpr const char* DEFAULT_LISTS = "special://xbmc/system/contentfilterlists.xml";
// how often a list that names no expiry is checked, and a failed fetch tried again
constexpr std::chrono::seconds GENERATION_CHECK_INTERVAL = std::chrono::hours{6};

struct timespec Boottime()
{
  struct timespec now{};
  clock_gettime(CLOCK_BOOTTIME, &now);
  return now;
}

struct timespec After(const struct timespec& now, int64_t seconds)
{
  struct timespec then = now;
  then.tv_sec += seconds;
  return then;
}

bool Before(const struct timespec& a, const struct timespec& b)
{
  return a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec);
}

int64_t NextCheckSeconds(int64_t seconds)
{
  return seconds > 0 ? seconds : GENERATION_CHECK_INTERVAL.count();
}

std::map<std::string, std::string> DefaultLists()
{
  std::map<std::string, std::string> lists;
  CXBMCTinyXML doc;
  const TiXmlElement* root = doc.LoadFile(DEFAULT_LISTS) ? doc.RootElement() : nullptr;
  if (!root || root->ValueStr() != "contentfilterlists")
  {
    CLog::Log(LOGERROR, "CWebFilterLists::{}: unable to load {}", __FUNCTION__, DEFAULT_LISTS);
    return lists;
  }

  for (const TiXmlElement* list = root->FirstChildElement("list"); list;
       list = list->NextSiblingElement("list"))
  {
    const TiXmlNode* url = list->FirstChild();
    lists[XMLUtils::GetAttribute(list, "name")] = url ? url->ValueStr() : "";
  }
  return lists;
}

int HttpStatus(const CHttpHeader& header)
{
  const std::vector<std::string> fields = StringUtils::Split(header.GetProtoLine(), ' ');
  return fields.size() > 1 ? std::atoi(fields[1].c_str()) : 0;
}

// the published generation of a list, as its ETag or else its Last-Modified date
bool SameGeneration(const CHttpHeader& header, const std::string& etag, const std::string& modified)
{
  const std::string publishedEtag = header.GetValue("etag");
  if (!publishedEtag.empty())
    return publishedEtag == etag;
  const std::string publishedModified = header.GetValue("last-modified");
  return !publishedModified.empty() && publishedModified == modified;
}

bool WriteFile(const std::string& path, const std::string& data)
{
  const std::string temp = path + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(temp, true))
    return false;
  const bool written = file.Write(data.data(), data.size()) == static_cast<ssize_t>(data.size());
  file.Close();
  return written && XFILE::CFile::Rename(temp, path);
}

} // unnamed namespace

int64_t KODI::WEB::ListExpiresSeconds(const std::string& list)
{
  std::istringstream lines(list);
  std::string line;
  std::getline(lines, line);
  if (!StringUtils::StartsWith(line, "["))
    lines.seekg(0);
  while (std::getline(lines, line) && StringUtils::StartsWith(line, "!"))
  {
    std::string field = line.substr(1);
    StringUtils::Trim(field);
    if (!StringUtils::StartsWithNoCase(field, "Expires:"))
      continue;

    const std::vector<std::string> words = StringUtils::Split(field.substr(8), ' ', 3);
    std::vector<std::string> value;
    for (const auto& word : words)
      if (!word.empty())
        value.push_back(word);
    if (value.size() < 2)
      return 0;

    const int64_t count = std::atoll(value[0].c_str());
    if (StringUtils::StartsWithNoCase(value[1], "day"))
      return count * 24 * 60 * 60;
    if (StringUtils::StartsWithNoCase(value[1], "hour"))
      return count * 60 * 60;
    return 0;
  }
  return 0;
}

int64_t KODI::WEB::ExpiresSecondsLeft(const std::string& publishedDate,
                                      const std::string& fetchedDate,
                                      const std::string& expires)
{
  // both times come from the server, as the local clock may not be set yet
  const int64_t seconds = std::atoll(expires.c_str());
  const CDateTime now = CDateTime::FromRFC1123DateTime(publishedDate);
  const CDateTime then = CDateTime::FromRFC1123DateTime(fetchedDate);
  if (seconds <= 0 || !now.IsValid() || !then.IsValid())
    return 0;

  return seconds - (now - then).GetSecondsTotal();
}

CWebFilterLists::CWebFilterLists(IWebHost& host, CEvent& changed)
  : CThread("WebFilterLists"),
    m_host(host),
    m_changed(changed)
{
}

CWebFilterLists::~CWebFilterLists()
{
  m_bStop = true;
  Wake();
  StopThread(true);
  if (m_wakeFd >= 0)
    close(m_wakeFd);
  if (m_clockFd >= 0)
    close(m_clockFd);
  if (m_deadlineFd >= 0)
    close(m_deadlineFd);
}

void CWebFilterLists::Start(const std::set<std::string>& used)
{
  std::map<std::string, std::string> lists = DefaultLists();
  const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  for (const auto& [name, url] : advanced->m_webFilterLists)
    lists[name] = url;

  for (const auto& [name, url] : lists)
  {
    if (!m_host.IsValidName(name))
      CLog::Log(LOGWARNING, "CWebFilterLists::{}: \"{}\" cannot name a list", __FUNCTION__, name);
    else if (!url.empty())
      m_lists.emplace(name, url);
  }

  m_dir = CSpecialProtocol::TranslatePath(LIST_DIR);
  XFILE::CDirectory::Create(m_dir);
  RemoveUnconfigured();

  m_wakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  m_clockFd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
  m_deadlineFd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
  if (m_wakeFd < 0 || m_clockFd < 0 || m_deadlineFd < 0)
  {
    CLog::Log(LOGERROR, "CWebFilterLists::{}: no event descriptors, lists are not fetched",
              __FUNCTION__);
    return;
  }

  std::unique_lock lock(m_lock);
  for (const auto& name : used)
    Track(name);
  if (m_wanted.empty())
    return;
  m_started = true;
  Create();
}

void CWebFilterLists::RemoveUnconfigured()
{
  CFileItemList items;
  XFILE::CDirectory::GetDirectory(m_dir, items, "", XFILE::DIR_FLAG_NO_FILE_DIRS);
  for (const auto& item : items)
  {
    const std::string name = URIUtils::ReplaceExtension(URIUtils::GetFileName(item->GetPath()), "");
    if (!m_lists.count(name))
      XFILE::CFile::Delete(item->GetPath());
  }
}

bool CWebFilterLists::Track(const std::string& name)
{
  if (!m_lists.count(name) || !m_wanted.insert(name).second)
    return false;
  m_pending.insert(name);
  return true;
}

void CWebFilterLists::Want(const std::string& name)
{
  std::unique_lock lock(m_lock);
  if (m_wakeFd < 0)
    return;
  if (!Track(name))
  {
    // a list not fetched yet is tried again as soon as a web app wants it
    if (m_started && m_pending.count(name))
    {
      m_fetchFailed.erase(name);
      Wake();
    }
    return;
  }

  if (m_started)
  {
    Wake();
    return;
  }
  m_started = true;
  Create();
}

void CWebFilterLists::Wake()
{
  if (m_wakeFd >= 0)
    eventfd_write(m_wakeFd, 1);
}

void CWebFilterLists::ArmClockChange()
{
  struct itimerspec never = {};
  never.it_value.tv_sec = std::numeric_limits<time_t>::max();
  timerfd_settime(m_clockFd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &never, nullptr);
}

void CWebFilterLists::ArmDeadline()
{
  struct timespec deadline{};
  deadline.tv_sec = std::numeric_limits<time_t>::max();
  for (const auto& entry : m_deadlines)
    if (Before(entry.second, deadline))
      deadline = entry.second;

  struct itimerspec spec{};
  spec.it_value = deadline;
  timerfd_settime(m_deadlineFd, TFD_TIMER_ABSTIME, &spec, nullptr);
}

CWebFilterLists::Wakeup CWebFilterLists::Wait(bool retry)
{
  struct pollfd fds[3] = {{m_wakeFd, POLLIN, 0}, {m_clockFd, POLLIN, 0}, {m_deadlineFd, POLLIN, 0}};
  uint64_t count;

  while (!m_bStop)
  {
    ArmClockChange();
    ArmDeadline();
    const int ready = poll(fds, 3, -1);
    if (ready < 0 && errno != EINTR)
      return Wakeup::STOP;

    eventfd_t wakes = 0;
    eventfd_read(m_wakeFd, &wakes);
    if (wakes)
      return Wakeup::WANTED;
    if (read(m_clockFd, &count, sizeof(count)) < 0 && errno == ECANCELED && retry)
    {
      CLog::Log(LOGINFO, "CWebFilterLists::{}: the clock was set, retrying", __FUNCTION__);
      return Wakeup::CLOCK;
    }
    if (read(m_deadlineFd, &count, sizeof(count)) >= 0)
      return Wakeup::DUE;
  }
  return Wakeup::STOP;
}

void CWebFilterLists::Process()
{
  Wakeup wakeup = Wakeup::DUE;
  while (wakeup != Wakeup::STOP && !m_bStop)
    wakeup = Wait(!FetchAll());
}

bool CWebFilterLists::FetchAll()
{
  const struct timespec now = Boottime();
  std::set<std::string> names;
  std::unique_lock lock(m_lock);
  for (const auto& name : m_wanted)
  {
    const auto due = m_deadlines.find(name);
    if (m_pending.count(name) || due == m_deadlines.end() || Before(due->second, now))
      names.insert(name);
  }
  lock.unlock();

  bool fetched = true;
  for (const auto& name : names)
  {
    if (m_bStop)
      break;

    const FetchResult result = Fetch(name, m_lists.at(name));
    m_deadlines[name] = After(Boottime(), result.seconds);
    lock.lock();
    const auto progress = m_progress.find(name);
    if (progress != m_progress.end() && progress->second.stage == Stage::FETCH)
      m_progress.erase(progress);
    if (result.result == Result::FAILED)
    {
      fetched = false;
      m_pending.insert(name);
    }
    else
      m_pending.erase(name);
    const bool hand = result.result == Result::UPDATED || !m_handed.count(name);
    lock.unlock();

    const bool stored = !hand || Hand(name);
    lock.lock();
    if (result.result == Result::FAILED && !stored)
      m_fetchFailed.insert(name);
    else
      m_fetchFailed.erase(name);
    lock.unlock();
    m_changed.Set();
  }
  return fetched;
}

bool CWebFilterLists::Hand(const std::string& name)
{
  const std::string path = m_dir + name + ".txt";
  if (!XFILE::CFile::Exists(path, false))
    return false;

  // the client applies the generation it prepared last until it has prepared
  // this one; reset before it is sent, as the client's answer may come right after
  std::unique_lock lock(m_lock);
  m_handed.insert(name);
  m_prepareFailed.erase(name);
  m_progress.erase(name);
  lock.unlock();
  m_host.SetContentFilterList(name, path);
  return true;
}

CWebFilterLists::ListState CWebFilterLists::State(const std::string& name) const
{
  std::unique_lock lock(m_lock);
  if (!m_lists.count(name))
    return ListState::UNKNOWN;
  if (m_prepared.count(name))
    return ListState::PREPARED;
  if (m_prepareFailed.count(name))
    return ListState::PREPARE_FAILED;
  if (m_handed.count(name))
    return ListState::PREPARING;
  if (m_fetchFailed.count(name))
    return ListState::FETCH_FAILED;
  return ListState::FETCHING;
}

CWebFilterLists::Progress CWebFilterLists::GetProgress(const std::string& name) const
{
  std::unique_lock lock(m_lock);
  const auto progress = m_progress.find(name);
  return progress == m_progress.end() ? Progress{} : progress->second;
}

void CWebFilterLists::SetProgress(const std::string& name, const Progress& progress)
{
  std::unique_lock lock(m_lock);
  m_progress[name] = progress;
  lock.unlock();
  m_changed.Set();
}

void CWebFilterLists::OnProgress(const std::string& name,
                                 Stage stage,
                                 uint64_t done,
                                 uint64_t total)
{
  if (m_lists.count(name))
    SetProgress(name, {stage, done, total});
}

void CWebFilterLists::OnPrepared(const std::string& name, bool prepared)
{
  std::unique_lock lock(m_lock);
  m_progress.erase(name);
  if (prepared)
  {
    m_prepared.insert(name);
    m_prepareFailed.erase(name);
  }
  else
  {
    m_prepareFailed.insert(name);
    m_prepared.erase(name);
  }
  lock.unlock();
  m_changed.Set();
}

void CWebFilterLists::ClientGone()
{
  std::unique_lock lock(m_lock);
  m_prepared.clear();
  m_prepareFailed.clear();
  std::erase_if(m_progress, [](const auto& entry) { return entry.second.stage != Stage::FETCH; });
  lock.unlock();
  m_changed.Set();
}

CWebFilterLists::FetchResult CWebFilterLists::Fetch(const std::string& name, const std::string& url)
{
  const std::string path = m_dir + name + ".txt";
  const std::string metaPath = m_dir + name + ".meta";
  XFILE::CCurlFile http;
  // an encoded body has no length to tell a download cut short by
  http.SetAcceptEncoding("identity");

  int64_t stored = 0;
  std::vector<std::string> meta;
  std::vector<uint8_t> metaData;
  if (XFILE::CFile().LoadFile(metaPath, metaData) > 0)
    meta = StringUtils::Split(std::string(metaData.begin(), metaData.end()), '\n');
  if (meta.size() >= 3 && meta[0] == url && XFILE::CFile::Exists(path, false))
  {
    CHttpHeader published;
    if (XFILE::CCurlFile::GetHttpHeader(CURL(url), published))
    {
      stored = meta.size() >= 5 ? std::atoll(meta[4].c_str()) : 0;
      if (SameGeneration(published, meta[1], meta[2]))
      {
        CLog::Log(LOGINFO, "CWebFilterLists::{}: {} is unchanged", __FUNCTION__, name);
        return {Result::UNCHANGED, NextCheckSeconds(stored)};
      }
      if (stored > 0)
      {
        const int64_t left = ExpiresSecondsLeft(published.GetValue("date"), meta[3], meta[4]);
        if (left > 0)
        {
          CLog::Log(LOGINFO, "CWebFilterLists::{}: {} has not expired", __FUNCTION__, name);
          return {Result::UNCHANGED, left};
        }
      }
    }

    if (!meta[1].empty())
      http.SetRequestHeader("If-None-Match", meta[1]);
    if (!meta[2].empty())
      http.SetRequestHeader("If-Modified-Since", meta[2]);
  }

  // a range request makes a server answer 206 rather than 200 or 304
  if (!http.Open(CURL(url + "|seekable=0")))
  {
    CLog::Log(LOGWARNING, "CWebFilterLists::{}: {} cannot be fetched from {}", __FUNCTION__, name,
              UrlForLog(url));
    return {Result::FAILED, GENERATION_CHECK_INTERVAL.count()};
  }

  const int status = HttpStatus(http.GetHttpHeader());
  if (status == 304)
  {
    CLog::Log(LOGINFO, "CWebFilterLists::{}: {} is unchanged", __FUNCTION__, name);
    return {Result::UNCHANGED, NextCheckSeconds(stored)};
  }

  const int64_t length = http.GetLength();
  const uint64_t total = length > 0 ? length : 0;
  std::string list;
  char buffer[65536];
  ssize_t read;
  while ((read = http.Read(buffer, sizeof(buffer))) > 0)
  {
    list.append(buffer, read);
    SetProgress(name, {Stage::FETCH, list.size(), total});
  }
  const std::string etag = http.GetHttpHeader().GetValue("etag");
  const std::string modified = http.GetHttpHeader().GetValue("last-modified");
  const std::string fetched = http.GetHttpHeader().GetValue("date");
  http.Close();

  if (status != 200 || read < 0 || list.empty() || list.size() < total)
  {
    CLog::Log(LOGWARNING,
              "CWebFilterLists::{}: {}: HTTP status {}, {} bytes, keeping what is stored",
              __FUNCTION__, name, status, list.size());
    return {Result::FAILED, GENERATION_CHECK_INTERVAL.count()};
  }

  const int64_t period = ListExpiresSeconds(list);
  const std::string saved = StringUtils::Join(
      std::vector<std::string>{url, etag, modified, fetched, std::to_string(period), ""}, "\n");
  if (!WriteFile(path, list) || !WriteFile(metaPath, saved))
  {
    CLog::Log(LOGERROR, "CWebFilterLists::{}: {} cannot be stored in {}", __FUNCTION__, name,
              m_dir);
    return {Result::FAILED, GENERATION_CHECK_INTERVAL.count()};
  }

  CLog::Log(LOGINFO, "CWebFilterLists::{}: {} updated, {} bytes", __FUNCTION__, name, list.size());
  return {Result::UPDATED, NextCheckSeconds(period)};
}
