/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ContentFilterLists.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "XBDateTime.h"
#include "filesystem/CurlFile.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "interfaces/AnnouncementManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingDefinitions.h"
#include "utils/HttpHeader.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "web/filters/ContentRules.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

using namespace KODI::WEB;

namespace
{
constexpr const char* DEFAULT_LISTS = "special://xbmc/system/contentfilterlists.xml";
constexpr const char* LIST = ".txt";
constexpr const char* RULES = ".json";
constexpr const char* META = ".meta";

//! CGUIDialogProgress shows whole percent
constexpr uint64_t PROGRESS_STEPS = 100;

//! url, ETag, Last-Modified, Date of the fetch, period of "! Expires:" or the caching headers in
//! seconds
enum MetaLine
{
  META_URL,
  META_ETAG,
  META_MODIFIED,
  META_FETCHED,
  META_EXPIRES,
  META_LINES,
};

#if defined(TARGET_DARWIN)
// Darwin's CLOCK_MONOTONIC goes on while the system sleeps, as CLOCK_BOOTTIME does
constexpr clockid_t UPTIME_CLOCK = CLOCK_MONOTONIC;
#elif defined(CLOCK_BOOTTIME)
constexpr clockid_t UPTIME_CLOCK = CLOCK_BOOTTIME;
#endif

std::chrono::nanoseconds Uptime()
{
#if defined(TARGET_DARWIN) || defined(CLOCK_BOOTTIME)
  struct timespec now{};
  clock_gettime(UPTIME_CLOCK, &now);
  return std::chrono::seconds(now.tv_sec) + std::chrono::nanoseconds(now.tv_nsec);
#else
  return std::chrono::steady_clock::now().time_since_epoch();
#endif
}

//! A name the engines and the file names of the lists take
bool IsListName(std::string_view name)
{
  if (name.empty() || name == "." || name == "..")
    return false;
  return std::ranges::all_of(
      name,
      [](char c) { return StringUtils::isasciialphanum(c) || c == '.' || c == '_' || c == '-'; });
}

int HttpStatus(const CHttpHeader& header)
{
  const std::vector<std::string> fields = StringUtils::Split(header.GetProtoLine(), ' ');
  return fields.size() > 1 ? std::atoi(fields[1].c_str()) : 0;
}

//! The published generation of a list is its ETag, or else its Last-Modified date.
bool SameGeneration(const CHttpHeader& header, const std::string& etag, const std::string& modified)
{
  const std::string publishedEtag = header.GetValue("etag");
  if (!publishedEtag.empty())
    return publishedEtag == etag;
  const std::string publishedModified = header.GetValue("last-modified");
  return !publishedModified.empty() && publishedModified == modified;
}

bool WriteFile(const std::string& path, std::string_view data)
{
  const std::string temp = path + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(temp, true))
    return false;
  const bool written = file.Write(data.data(), data.size()) == static_cast<ssize_t>(data.size());
  file.Close();
  return written && XFILE::CFile::Rename(temp, path);
}

std::optional<std::string> ReadFile(const std::string& path)
{
  std::vector<uint8_t> data;
  if (!XFILE::CFile::Exists(path, false) || XFILE::CFile().LoadFile(path, data) <= 0)
    return {};
  return std::string(data.begin(), data.end());
}

std::vector<std::string> ReadMeta(const std::string& path)
{
  const std::optional<std::string> meta = ReadFile(path);
  if (!meta)
    return {};
  std::vector<std::string> lines = StringUtils::Split(*meta, '\n');
  lines.resize(META_LINES);
  return lines;
}

std::string_view NextLine(std::string_view& text)
{
  const size_t end = text.find('\n');
  std::string_view line = text.substr(0, end);
  text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  if (!line.empty() && line.back() == '\r')
    line.remove_suffix(1);
  return line;
}
} // namespace

int64_t KODI::WEB::ListExpiresSeconds(std::string_view list)
{
  if (list.starts_with('['))
    NextLine(list);

  while (!list.empty())
  {
    const std::string_view line = NextLine(list);
    if (!line.starts_with('!'))
      return 0;

    std::string field(line.substr(1));
    StringUtils::Trim(field);
    if (!StringUtils::StartsWithNoCase(field, "Expires:"))
      continue;

    std::vector<std::string> value;
    for (const std::string& word : StringUtils::Split(field.substr(8), ' ', 3))
    {
      if (!word.empty())
        value.push_back(word);
    }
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

int64_t KODI::WEB::HttpExpiresSeconds(const CHttpHeader& header)
{
  std::optional<int64_t> lifetime;
  for (const std::string& field : header.GetValues("cache-control"))
  {
    for (std::string directive : StringUtils::Split(field, ','))
    {
      StringUtils::Trim(directive);
      StringUtils::ToLower(directive);
      if (directive == "no-cache" || directive == "no-store")
        return 0;
      if (!directive.starts_with("max-age="))
        continue;
      std::string seconds = directive.substr(8);
      StringUtils::Trim(seconds, "\"");
      lifetime = std::atoll(seconds.c_str());
    }
  }

  if (!lifetime)
  {
    const CDateTime expires = CDateTime::FromRFC1123DateTime(header.GetValue("expires"));
    const CDateTime date = CDateTime::FromRFC1123DateTime(header.GetValue("date"));
    if (!expires.IsValid() || !date.IsValid())
      return 0;
    lifetime = (expires - date).GetSecondsTotal();
  }

  return std::max<int64_t>(0, *lifetime - std::atoll(header.GetValue("age").c_str()));
}

int64_t KODI::WEB::ExpiresSecondsLeft(const std::string& publishedDate,
                                      const std::string& fetchedDate,
                                      int64_t expires)
{
  const CDateTime published = CDateTime::FromRFC1123DateTime(publishedDate);
  const CDateTime fetched = CDateTime::FromRFC1123DateTime(fetchedDate);
  if (expires <= 0 || !published.IsValid() || !fetched.IsValid())
    return 0;

  return expires - (published - fetched).GetSecondsTotal();
}

std::map<std::string, std::string> KODI::WEB::ConfiguredContentFilterLists()
{
  std::map<std::string, std::string> lists;
  CXBMCTinyXML doc;
  const TiXmlElement* root = doc.LoadFile(DEFAULT_LISTS) ? doc.RootElement() : nullptr;
  if (!root || root->ValueStr() != "contentfilterlists")
    CLog::LogF(LOGERROR, "unable to load {}", DEFAULT_LISTS);

  for (const TiXmlElement* list = root ? root->FirstChildElement("list") : nullptr; list;
       list = list->NextSiblingElement("list"))
  {
    const TiXmlNode* url = list->FirstChild();
    lists[XMLUtils::GetAttribute(list, "name")] = url ? url->ValueStr() : "";
  }

  const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  for (const auto& [name, url] : advanced->m_webFilterLists)
    lists[name] = url;

  for (auto list = lists.begin(); list != lists.end();)
  {
    if (!IsListName(list->first))
      CLog::LogF(LOGWARNING, "\"{}\" cannot name a content filter list", list->first);
    if (!IsListName(list->first) || list->second.empty())
      list = lists.erase(list);
    else
      ++list;
  }
  return lists;
}

void KODI::WEB::SettingOptionsContentFilterListsFiller(
    const std::shared_ptr<const CSetting>& setting,
    std::vector<StringSettingOption>& list,
    std::string& current)
{
  for (const auto& [name, url] : ConfiguredContentFilterLists())
    list.emplace_back(name, name);
}

KODI::WEB::ContentFilterListWait KODI::WEB::NextContentFilterListWait(
    const std::vector<std::string>& lists,
    const std::function<ContentFilterListState(const std::string&)>& stateOf)
{
  ContentFilterListWait wait;
  for (const std::string& list : lists)
  {
    switch (stateOf(list))
    {
      case ContentFilterListState::PREPARED:
        break;
      case ContentFilterListState::FETCHING:
        // "Fetching the content filter list {0:s}"
        return {list, 40251, false};
      case ContentFilterListState::PREPARING:
        // "Preparing the content filter list {0:s}"
        if (wait.list.empty())
          wait = {list, 40252, false};
        break;
      default:
        return {list, 0, true};
    }
  }
  return wait;
}

CContentFilterLists::CContentFilterLists(std::map<std::string, std::string> lists,
                                         std::string directory,
                                         HandOver handOver,
                                         CEvent& changed)
  : CThread("ContentFilterLists"),
    m_lists(std::move(lists)),
    m_directory(std::move(directory)),
    m_handOver(std::move(handOver)),
    m_changed(changed)
{
  if (const auto announcements = CServiceBroker::GetAnnouncementManager())
    announcements->AddAnnouncer(this, ANNOUNCEMENT::System);
}

CContentFilterLists::~CContentFilterLists()
{
  if (const auto announcements = CServiceBroker::GetAnnouncementManager())
    announcements->RemoveAnnouncer(this);
  EndFetching();
}

void CContentFilterLists::EndFetching()
{
  m_bStop = true;
  m_wake.Set();
  StopThread(true);
}

std::string CContentFilterLists::PathOf(const std::string& name, const char* extension) const
{
  return URIUtils::AddFileToFolder(m_directory, name + extension);
}

void CContentFilterLists::RemoveUnconfigured()
{
  XFILE::CDirectory::Create(m_directory);
  CFileItemList items;
  XFILE::CDirectory::GetDirectory(m_directory, items, "", XFILE::DIR_FLAG_NO_FILE_DIRS);
  for (const auto& item : items)
  {
    const std::string name = URIUtils::ReplaceExtension(URIUtils::GetFileName(item->GetPath()), "");
    if (!m_lists.contains(name))
      XFILE::CFile::Delete(item->GetPath());
  }
}

void CContentFilterLists::Want(const std::string& name)
{
  if (!m_lists.contains(name))
    return;

  std::unique_lock lock(m_critSection);
  if (!m_wanted.insert(name).second && !m_fetchFailed.erase(name))
    return;

  m_toCheck.insert(name);
  if (!IsRunning())
    Create();
  lock.unlock();
  m_wake.Set();
  m_changed.Set();
}

void CContentFilterLists::Revalidate(const std::string& name)
{
  std::unique_lock lock(m_critSection);
  if (!m_revalidate.contains(name))
    return;

  m_toCheck.insert(name);
  lock.unlock();
  m_wake.Set();
}

ContentFilterListState CContentFilterLists::GetState(const std::string& name) const
{
  if (!m_lists.contains(name))
    return ContentFilterListState::UNKNOWN;

  std::unique_lock lock(m_critSection);
  if (m_prepared.contains(name))
    return ContentFilterListState::PREPARED;
  if (m_prepareFailed.contains(name))
    return ContentFilterListState::PREPARE_FAILED;
  if (m_handed.contains(name))
    return ContentFilterListState::PREPARING;
  if (m_fetchFailed.contains(name))
    return ContentFilterListState::FETCH_FAILED;
  return ContentFilterListState::FETCHING;
}

ContentFilterListProgress CContentFilterLists::GetProgress(const std::string& name) const
{
  std::unique_lock lock(m_critSection);
  const auto progress = m_progress.find(name);
  return progress == m_progress.end() ? ContentFilterListProgress{} : progress->second;
}

void CContentFilterLists::SetProgress(const std::string& name,
                                      const ContentFilterListProgress& progress)
{
  std::unique_lock lock(m_critSection);
  if (progress.stage == ContentFilterListStage::NONE)
    m_progress.erase(name);
  else
    m_progress[name] = progress;
  lock.unlock();
  m_changed.Set();
}

void CContentFilterLists::OnCompiling(const std::string& name, uint64_t done, uint64_t total)
{
  if (m_lists.contains(name))
    SetProgress(name, {ContentFilterListStage::COMPILE, done, total});
}

void CContentFilterLists::OnPrepared(const std::string& name, bool prepared)
{
  std::unique_lock lock(m_critSection);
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

void CContentFilterLists::Process()
{
  while (!m_bStop)
  {
    HandStored();
    CheckDue();
    WaitForWork();
  }
}

void CContentFilterLists::OnSystemEvent(const ANNOUNCEMENT::SystemEvent& event)
{
  // the time asleep counts towards the lists' periods, which the wait did not see pass
  if (std::holds_alternative<ANNOUNCEMENT::EVENT::SYSTEM::Wake>(event))
    m_wake.Set();
}

void CContentFilterLists::HandStored()
{
  std::set<std::string> names;
  {
    std::unique_lock lock(m_critSection);
    for (const std::string& name : m_wanted)
    {
      if (!m_handed.contains(name))
        names.insert(name);
    }
  }

  for (const std::string& name : names)
  {
    if (m_bStop)
      return;
    if (XFILE::CFile::Exists(PathOf(name, RULES), false))
      Hand(name);
    else if (XFILE::CFile::Exists(PathOf(name, LIST), false))
      HandConverted(name);
  }
}

void CContentFilterLists::CheckDue()
{
  std::set<std::string> names;
  {
    const std::chrono::nanoseconds now = Uptime();
    std::unique_lock lock(m_critSection);
    names = m_toCheck;
    for (const auto& [name, recheck] : m_rechecks)
    {
      if (recheck <= now)
        names.insert(name);
    }
  }

  for (const std::string& name : names)
  {
    if (m_bStop)
      return;

    const FetchResult fetched = Fetch(name, m_lists.at(name));
    std::unique_lock lock(m_critSection);
    const auto progress = m_progress.find(name);
    if (progress != m_progress.end() && progress->second.stage == ContentFilterListStage::FETCH)
      m_progress.erase(progress);
    m_toCheck.erase(name);
    if (fetched.recheck.count() > 0)
      m_rechecks[name] = Uptime() + fetched.recheck;
    else
      m_rechecks.erase(name);
    if (fetched.recheck.count() == 0 && fetched.conditional)
      m_revalidate.insert(name);
    else
      m_revalidate.erase(name);
    if (fetched.result == Result::FAILED && !m_handed.contains(name))
      m_fetchFailed.insert(name);
    lock.unlock();

    if (fetched.result == Result::UPDATED)
      HandConverted(name);
    SetChanged();
  }
}

void CContentFilterLists::HandConverted(const std::string& name)
{
  if (Convert(name))
  {
    Hand(name);
    return;
  }

  // the backend keeps a generation handed before
  std::unique_lock lock(m_critSection);
  if (!m_handed.contains(name))
    m_prepareFailed.insert(name);
}

void CContentFilterLists::WaitForWork()
{
  std::optional<std::chrono::nanoseconds> next;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& [name, recheck] : m_rechecks)
    {
      if (!next || recheck < *next)
        next = recheck;
    }
  }

  if (!next)
  {
    m_wake.Wait();
    return;
  }

  const std::chrono::nanoseconds left = *next - Uptime();
  if (left.count() > 0)
    m_wake.Wait(left);
}

bool CContentFilterLists::Convert(const std::string& name)
{
  const std::optional<std::string> list = ReadFile(PathOf(name, LIST));
  if (!list)
    return false;

  uint64_t step = 0;
  const auto progress = [this, &name, &step](size_t done, size_t total)
  {
    if (done * PROGRESS_STEPS / total == step)
      return;
    step = done * PROGRESS_STEPS / total;
    SetProgress(name, {ContentFilterListStage::CONVERT, done, total});
  };
  const ContentRules rules = ConvertAdblockFilters(*list, progress);
  SetProgress(name, {});
  CLog::LogF(LOGINFO, "{}: {} rules; {}", name, rules.count, FormatContentFilterStats(rules.stats));
  if (rules.count == 0 || rules.count > MAX_CONTENT_RULES)
  {
    CLog::LogF(LOGERROR, "{}: {} rules, the engines take 1 to {}", name, rules.count,
               MAX_CONTENT_RULES);
    return false;
  }
  if (!WriteFile(PathOf(name, RULES), rules.json))
  {
    CLog::LogF(LOGERROR, "{}: the rules cannot be stored in {}", name, m_directory);
    return false;
  }
  return true;
}

void CContentFilterLists::Hand(const std::string& name)
{
  {
    // the backend applies the rules it prepared last until it has prepared these
    std::unique_lock lock(m_critSection);
    m_handed.insert(name);
    m_fetchFailed.erase(name);
    m_prepareFailed.erase(name);
    m_progress.erase(name);
  }
  SetChanged();
  m_handOver(name, PathOf(name, RULES));
}

void CContentFilterLists::SetChanged()
{
  m_changed.Set();
}

bool CContentFilterLists::StoreList(const std::string& name,
                                    const std::string& list,
                                    const std::string& meta)
{
  if (WriteFile(PathOf(name, LIST), list) && WriteFile(PathOf(name, META), meta))
    return true;

  CLog::LogF(LOGERROR, "{} cannot be stored in {}", name, m_directory);
  return false;
}

CContentFilterLists::FetchResult CContentFilterLists::Fetch(const std::string& name,
                                                            const std::string& url)
{
  XFILE::CCurlFile http;
  // an encoded body has no length to tell a download cut short by
  http.SetAcceptEncoding("identity");

  std::chrono::seconds period{0};
  bool conditional = false;
  const std::vector<std::string> meta = ReadMeta(PathOf(name, META));
  if (!meta.empty() && meta[META_URL] == url && XFILE::CFile::Exists(PathOf(name, LIST), false))
  {
    period = std::chrono::seconds(std::atoll(meta[META_EXPIRES].c_str()));
    conditional = !meta[META_ETAG].empty() || !meta[META_MODIFIED].empty();
    // without a period, the conditional request below tells all
    CHttpHeader published;
    if (period.count() > 0 && XFILE::CCurlFile::GetHttpHeader(CURL(url), published))
    {
      if (SameGeneration(published, meta[META_ETAG], meta[META_MODIFIED]))
      {
        CLog::LogF(LOGINFO, "{} is unchanged", name);
        return {Result::UNCHANGED, period, conditional};
      }
      // both dates are the server's, so the local clock need not be set
      const int64_t left =
          ExpiresSecondsLeft(published.GetValue("date"), meta[META_FETCHED], period.count());
      if (left > 0)
      {
        CLog::LogF(LOGINFO, "{} has not expired", name);
        return {Result::UNCHANGED, std::chrono::seconds(left), conditional};
      }
    }

    if (!meta[META_ETAG].empty())
      http.SetRequestHeader("If-None-Match", meta[META_ETAG]);
    if (!meta[META_MODIFIED].empty())
      http.SetRequestHeader("If-Modified-Since", meta[META_MODIFIED]);
  }

  // a range request makes a server answer 206 rather than 200 or 304
  if (!http.Open(CURL(url + "|seekable=0")))
  {
    CLog::LogF(LOGWARNING, "{} cannot be fetched from {}", name, CURL::GetRedacted(url));
    return {Result::FAILED, period, conditional};
  }

  const int status = HttpStatus(http.GetHttpHeader());
  if (status == 304)
  {
    CLog::LogF(LOGINFO, "{} is unchanged", name);
    return {Result::UNCHANGED, period, conditional};
  }

  const int64_t length = http.GetLength();
  const uint64_t total = length > 0 ? length : 0;
  std::string list;
  std::vector<char> buffer(64 * 1024);
  ssize_t read;
  while ((read = http.Read(buffer.data(), buffer.size())) > 0 && !m_bStop)
  {
    list.append(buffer.data(), read);
    SetProgress(name, {ContentFilterListStage::FETCH, list.size(), total});
  }
  const std::string etag = http.GetHttpHeader().GetValue("etag");
  const std::string modified = http.GetHttpHeader().GetValue("last-modified");
  const std::string fetched = http.GetHttpHeader().GetValue("date");
  const int64_t fresh = HttpExpiresSeconds(http.GetHttpHeader());
  http.Close();

  if (status != 200 || read != 0 || list.empty() || list.size() < total)
  {
    CLog::LogF(LOGWARNING, "{}: HTTP status {}, {} bytes, keeping what is stored", name, status,
               list.size());
    return {Result::FAILED, period, conditional};
  }

  period = std::chrono::seconds(ListExpiresSeconds(list));
  if (period.count() == 0)
    period = std::chrono::seconds(fresh);
  const std::string saved = StringUtils::Join(
      std::vector<std::string>{url, etag, modified, fetched, std::to_string(period.count()), ""},
      "\n");
  if (!StoreList(name, list, saved))
    return {Result::FAILED, period, conditional};

  CLog::LogF(LOGINFO, "{} updated, {} bytes", name, list.size());
  return {Result::UPDATED, period, !etag.empty() || !modified.empty()};
}
