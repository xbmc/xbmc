/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/lib/SettingDefinitions.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "utils/HttpHeader.h"
#include "utils/URIUtils.h"
#include "web/filters/ContentFilterLists.h"

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
constexpr const char* FETCHED = "Thu, 01 Jan 2026 12:00:00 GMT";
constexpr const char* URL = "https://lists.example/easylist.txt";
constexpr std::string_view FILTERS{"! Expires: 4 days\n||ads.example^\n"};
constexpr std::string_view UNDATED{"||ads.example^\n"};

/*!
 * Lists whose fetch the test decides: a list is fetched as the test sets it, unchanged if it was
 * fetched so before, and fails without one.
 */
class CTestLists : public CContentFilterLists
{
public:
  CTestLists(const std::string& directory, CEvent& changed)
    : CContentFilterLists(
          {{"easylist", URL}, {"plain", URL}, {"dated", URL}, {"bare", URL}},
          directory,
          [this](const std::string& name, const std::string& file)
          {
            std::unique_lock lock(m_section);
            m_handed.push_back(name + " " + URIUtils::GetFileName(file));
          },
          changed)
  {
  }
  ~CTestLists() override { EndFetching(); }

  void SetFetched(std::string_view list) { SetFetched("easylist", list, {}, true); }

  /*!
   * \param recheck the period the list states
   * \param conditional the list has an ETag or a Last-Modified date
   */
  void SetFetched(const std::string& name,
                  std::string_view list,
                  std::chrono::seconds recheck,
                  bool conditional)
  {
    std::unique_lock lock(m_section);
    m_answers[name] = {std::string(list), recheck, conditional};
  }

  std::vector<std::string> Handed() const
  {
    std::unique_lock lock(m_section);
    return m_handed;
  }

  unsigned int Fetches(const std::string& name) const
  {
    std::unique_lock lock(m_section);
    const auto fetches = m_fetches.find(name);
    return fetches == m_fetches.end() ? 0 : fetches->second;
  }

  using CContentFilterLists::PathOf;

protected:
  FetchResult Fetch(const std::string& name, const std::string& url) override
  {
    std::unique_lock lock(m_section);
    m_fetches[name]++;
    const auto answer = m_answers.find(name);
    if (answer == m_answers.end() || answer->second.list.empty())
      return {Result::FAILED};

    const Answer& fetched = answer->second;
    if (std::exchange(m_stored[name], fetched.list) == fetched.list)
      return {Result::UNCHANGED, fetched.recheck, fetched.conditional};
    StoreList(name, fetched.list, url + "\n\n\n" + FETCHED + "\n0\n");
    return {Result::UPDATED, fetched.recheck, fetched.conditional};
  }

private:
  struct Answer
  {
    std::string list;
    std::chrono::seconds recheck{0};
    bool conditional{false};
  };

  mutable CCriticalSection m_section;
  std::map<std::string, Answer> m_answers;
  std::map<std::string, std::string> m_stored;
  std::map<std::string, unsigned int> m_fetches;
  std::vector<std::string> m_handed;
};

CHttpHeader HeaderOf(const std::string& fields)
{
  CHttpHeader header;
  header.Parse("HTTP/1.1 200 OK\r\n" + fields + "\r\n");
  return header;
}

class TestContentFilterLists : public testing::Test
{
protected:
  void SetUp() override
  {
    m_directory = CSpecialProtocol::TranslatePath("special://temp/contentfilterlists-test/");
    XFILE::CDirectory::RemoveRecursive(m_directory);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_directory));
  }

  void TearDown() override { XFILE::CDirectory::RemoveRecursive(m_directory); }

  //! A regression leaves the test waiting here, as no time limit tells a slow run from a lost one.
  void WaitFor(CEvent& changed, const std::function<bool()>& done)
  {
    while (!done())
      changed.Wait();
  }

  void Store(const std::string& file, std::string_view content)
  {
    XFILE::CFile out;
    ASSERT_TRUE(out.OpenForWrite(URIUtils::AddFileToFolder(m_directory, file), true));
    ASSERT_EQ(static_cast<ssize_t>(content.size()), out.Write(content.data(), content.size()));
  }

  std::string m_directory;
};
} // namespace

TEST(TestContentFilterListExpiry, TheExpiresLineNamesDays)
{
  EXPECT_EQ(ListExpiresSeconds("! Expires: 7 days\n||ads.example^\n"), 7 * 24 * 60 * 60);
}

TEST(TestContentFilterListExpiry, TheExpiresLineNamesHours)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! Expires: 12 hours\n||ads.example^\n"), 12 * 60 * 60);
}

TEST(TestContentFilterListExpiry, TheExpiresLineIsCaseInsensitive)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\r\n! expires: 1 day (update frequency)\r\n"), 24 * 60 * 60);
}

TEST(TestContentFilterListExpiry, AListWithoutAnExpiresLineNamesNoPeriod)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n||ads.example^\n! Expires: 1 day\n"), 0);
}

TEST(TestContentFilterListExpiry, AnExpiresLineWithoutAValueNamesNoPeriod)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! Expires:\n"), 0);
}

TEST(TestContentFilterListExpiry, AnExpiresLineWithAnUnknownUnitNamesNoPeriod)
{
  EXPECT_EQ(ListExpiresSeconds("[list]\n! Expires: 2 weeks\n"), 0);
}

TEST(TestContentFilterListExpiry, TheServersDatesTellTheTimeLeft)
{
  EXPECT_EQ(ExpiresSecondsLeft("Thu, 01 Jan 2026 18:00:00 GMT", FETCHED, 86400),
            86400 - 6 * 60 * 60);
  EXPECT_EQ(ExpiresSecondsLeft("Fri, 02 Jan 2026 12:00:00 GMT", FETCHED, 86400), 0);
  EXPECT_EQ(ExpiresSecondsLeft("Sat, 03 Jan 2026 12:00:00 GMT", FETCHED, 86400), -86400);
}

TEST(TestContentFilterListExpiry, NoTimeLeftWithoutAPeriodOrDates)
{
  EXPECT_EQ(ExpiresSecondsLeft("Thu, 01 Jan 2026 18:00:00 GMT", FETCHED, 0), 0);
  EXPECT_EQ(ExpiresSecondsLeft("not a date", FETCHED, 86400), 0);
  EXPECT_EQ(ExpiresSecondsLeft("Thu, 01 Jan 2026 12:00:00 GMT", "not a date", 86400), 0);
}

TEST(TestContentFilterListExpiry, MaxAgeLessAgeTellsHowLongAResponseIsFresh)
{
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Cache-Control: public, max-age=7200\r\n"
                                        "Expires: Thu, 01 Jan 2026 12:06:00 GMT\r\n"
                                        "Date: Thu, 01 Jan 2026 12:00:00 GMT\r\n"
                                        "Age: 117\r\n")),
            7200 - 117);
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Cache-Control: max-age=\"600\"\r\n")), 600);
}

TEST(TestContentFilterListExpiry, WithoutMaxAgeExpiresLessDateTellsHowLongAResponseIsFresh)
{
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Expires: Thu, 01 Jan 2026 18:00:00 GMT\r\n"
                                        "Date: Thu, 01 Jan 2026 12:00:00 GMT\r\n")),
            6 * 60 * 60);
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Expires: 0\r\nDate: Thu, 01 Jan 2026 12:00:00 GMT\r\n")),
            0);
}

TEST(TestContentFilterListExpiry, AResponseToRevalidateOrWithoutCachingHeadersStatesNoPeriod)
{
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Cache-Control: no-cache, max-age=7200\r\n")), 0);
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Cache-Control: max-age=7200, No-Store\r\n")), 0);
  EXPECT_EQ(HttpExpiresSeconds(HeaderOf("Last-Modified: Thu, 01 Jan 2026 12:00:00 GMT\r\n")), 0);
}

TEST(TestContentFilterListSetting, OffersTheConfiguredLists)
{
  std::vector<StringSettingOption> options;
  std::string current;
  SettingOptionsContentFilterListsFiller(nullptr, options, current);

  std::vector<std::string> names;
  for (const StringSettingOption& option : options)
    names.emplace_back(option.value);
  EXPECT_EQ(names, (std::vector<std::string>{"easylist", "easyprivacy"}));
}

TEST_F(TestContentFilterLists, AFetchedListIsConvertedAndHandedOver)
{
  CEvent changed;
  CTestLists lists(m_directory, changed);
  lists.SetFetched(FILTERS);
  EXPECT_EQ(ContentFilterListState::FETCHING, lists.GetState("easylist"));

  lists.Want("easylist");
  WaitFor(changed, [&lists] { return !lists.Handed().empty(); });

  EXPECT_EQ(std::vector<std::string>{"easylist easylist.json"}, lists.Handed());
  EXPECT_EQ(ContentFilterListState::PREPARING, lists.GetState("easylist"));
  EXPECT_EQ(ContentFilterListStage::NONE, lists.GetProgress("easylist").stage);
  std::vector<uint8_t> rules;
  ASSERT_GT(XFILE::CFile().LoadFile(lists.PathOf("easylist", ".json"), rules), 0);
  EXPECT_NE(std::string::npos, std::string(rules.begin(), rules.end()).find(R"(ads\\.example)"));

  lists.OnPrepared("easylist", true);
  EXPECT_EQ(ContentFilterListState::PREPARED, lists.GetState("easylist"));
}

TEST_F(TestContentFilterLists, AStoredListIsHandedOverWhenTheFetchFails)
{
  Store("easylist.json", R"([{"trigger":{"url-filter":"."},"action":{"type":"block"}}])");
  CEvent changed;
  CTestLists lists(m_directory, changed);

  lists.Want("easylist");
  WaitFor(changed, [&lists] { return !lists.Handed().empty(); });

  EXPECT_EQ(ContentFilterListState::PREPARING, lists.GetState("easylist"));
  lists.OnPrepared("easylist", false);
  EXPECT_EQ(ContentFilterListState::PREPARE_FAILED, lists.GetState("easylist"));
}

TEST_F(TestContentFilterLists, AFailedFetchIsTriedAgainWhenTheListIsWanted)
{
  CEvent changed;
  CTestLists lists(m_directory, changed);

  lists.Want("easylist");
  WaitFor(changed,
          [&lists] { return lists.GetState("easylist") == ContentFilterListState::FETCH_FAILED; });
  EXPECT_TRUE(lists.Handed().empty());

  lists.SetFetched(FILTERS);
  lists.Want("easylist");
  WaitFor(changed, [&lists] { return !lists.Handed().empty(); });
  EXPECT_EQ(ContentFilterListState::PREPARING, lists.GetState("easylist"));
}

TEST_F(TestContentFilterLists, AListWithoutRulesCannotBePrepared)
{
  CEvent changed;
  CTestLists lists(m_directory, changed);
  lists.SetFetched("! Expires: 4 days\n");

  lists.Want("easylist");
  WaitFor(changed, [&lists]
          { return lists.GetState("easylist") == ContentFilterListState::PREPARE_FAILED; });
  EXPECT_TRUE(lists.Handed().empty());
}

TEST_F(TestContentFilterLists, TheBackendTellsHowFarItCompiles)
{
  CEvent changed;
  CTestLists lists(m_directory, changed);

  lists.OnCompiling("easylist", 40, 100);
  lists.OnCompiling("other", 1, 2);

  const ContentFilterListProgress progress = lists.GetProgress("easylist");
  EXPECT_EQ(ContentFilterListStage::COMPILE, progress.stage);
  EXPECT_EQ(40u, progress.done);
  EXPECT_EQ(100u, progress.total);
  EXPECT_EQ(ContentFilterListStage::NONE, lists.GetProgress("other").stage);
  lists.OnPrepared("easylist", true);
  EXPECT_EQ(ContentFilterListStage::NONE, lists.GetProgress("easylist").stage);
}

TEST_F(TestContentFilterLists, AListThatStatesNoPeriodIsCheckedWhenAViewStarts)
{
  CEvent changed;
  CTestLists lists(m_directory, changed);
  lists.SetFetched("plain", UNDATED, {}, true);
  lists.Want("plain");
  WaitFor(changed, [&lists] { return lists.Handed().size() == 1; });

  lists.Revalidate("plain");
  WaitFor(changed, [&lists] { return lists.Fetches("plain") == 2; });
  EXPECT_EQ(1u, lists.Handed().size());

  lists.SetFetched("plain", "||ads.example^\n||tracker.example^\n", {}, true);
  lists.Revalidate("plain");
  WaitFor(changed, [&lists] { return lists.Handed().size() == 2; });
  EXPECT_EQ(3u, lists.Fetches("plain"));
}

TEST_F(TestContentFilterLists, OnlyAListWithoutAPeriodAndWithAGenerationIsCheckedWhenAViewStarts)
{
  CEvent changed;
  CTestLists lists(m_directory, changed);
  lists.SetFetched("dated", FILTERS, std::chrono::hours(4 * 24), true);
  lists.SetFetched("bare", UNDATED, {}, false);
  lists.SetFetched("plain", UNDATED, {}, true);
  lists.Want("dated");
  lists.Want("bare");
  lists.Want("plain");
  WaitFor(changed, [&lists] { return lists.Handed().size() == 3; });

  // one thread checks the lists, so a check of the others would come before the one of plain
  lists.Revalidate("dated");
  lists.Revalidate("bare");
  lists.Revalidate("plain");
  WaitFor(changed, [&lists] { return lists.Fetches("plain") == 2; });
  EXPECT_EQ(1u, lists.Fetches("dated"));
  EXPECT_EQ(1u, lists.Fetches("bare"));
}

TEST_F(TestContentFilterLists, OnlyConfiguredListsAreKept)
{
  Store("easylist.json", "[]");
  Store("other.txt", "||ads.example^\n");
  CEvent changed;
  CTestLists lists(m_directory, changed);

  lists.RemoveUnconfigured();
  lists.Want("other");

  EXPECT_TRUE(XFILE::CFile::Exists(lists.PathOf("easylist", ".json")));
  EXPECT_FALSE(XFILE::CFile::Exists(lists.PathOf("other", ".txt")));
  EXPECT_EQ(ContentFilterListState::UNKNOWN, lists.GetState("other"));
}
