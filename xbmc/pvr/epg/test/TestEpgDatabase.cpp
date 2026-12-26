/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_epg.h"
#include "dbwrappers/Database.h"
#include "filesystem/SpecialProtocol.h"
#include "pvr/epg/EpgChannelData.h"
#include "pvr/epg/EpgDatabase.h"
#include "pvr/epg/EpgInfoTag.h"
#include "pvr/epg/EpgTagsContainer.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"

#include <cstdint>
#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace PVR;

namespace
{

constexpr int EPG_ID = 1;
constexpr unsigned int BROADCAST_UID = 4242;
constexpr unsigned int PERSISTED_BROADCAST_UID = 4243;
constexpr int CLIENT_ID = 1;
constexpr int CHANNEL_UID = 1;

// Past the unsigned 32-bit ceiling of 2106-02-07, and so past the signed one of 2038-01-19 as
// well: a value this size survives neither width, whichever way it is converted.
constexpr int64_t START = 7258114800; // 2199-12-31 23:00:00 UTC
constexpr int64_t END = 7258118400; // 2200-01-01 00:00:00 UTC

// the persisted tag gets its own slot, because (idEpg, iStartTime) is unique and a REPLACE on the
// seeded row would delete it
constexpr int64_t PERSISTED_START = START + 7200;
constexpr int64_t PERSISTED_END = END + 7200;

class TestEpgDatabase : public ::testing::Test
{
protected:
  void SetUp() override
  {
    // the tag constructor shifts by this and the read path does not, so the round trip through
    // the database is an identity only at zero
    auto& correction{
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iPVRTimeCorrection};
    m_savedTimeCorrection = correction;
    correction = 0;

    DatabaseSettings settings;
    settings.type = "sqlite3";
    settings.host = CSpecialProtocol::TranslatePath("special://temp/");

    m_database = std::make_shared<CPVREpgDatabase>();
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
              m_database->Connect("TestEpgDatabase", settings, true));

    // the database file outlives a single test, and a test that persists a tag leaves it behind,
    // so start every one of them from the same single row
    ASSERT_TRUE(m_database->ExecuteQuery("DELETE FROM epgtags;"));

    // inserted directly, so that a read can be tested without depending on the write
    ASSERT_TRUE(m_database->ExecuteQuery(
        StringUtils::Format("REPLACE INTO epgtags (idEpg, iBroadcastUid, iStartTime, iEndTime, "
                            "sTitle) VALUES ({}, {}, {}, {}, 'Far Future Programme');",
                            EPG_ID, BROADCAST_UID, START, END)));
  }

  void TearDown() override
  {
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iPVRTimeCorrection =
        m_savedTimeCorrection;
  }

  bool InsertTag(int64_t start, int64_t end, int epgId = EPG_ID) const
  {
    return m_database->ExecuteQuery(StringUtils::Format(
        "REPLACE INTO epgtags (idEpg, iStartTime, iEndTime) VALUES ({}, {}, {});", epgId, start,
        end));
  }

  bool DeleteTagsByMinEndMaxStartTime(int64_t minEnd, int64_t maxStart) const
  {
    return m_database->QueueDeleteEpgTagsByMinEndMaxStartTimeQuery(
               EPG_ID, CDateTime::FromSecondsSinceEpoch(minEnd),
               CDateTime::FromSecondsSinceEpoch(maxStart)) &&
           m_database->CommitDeleteQueries();
  }

  bool HasTagAt(int64_t start, int epgId = EPG_ID) const
  {
    return m_database->GetEpgTagByStartTime(epgId, CDateTime::FromSecondsSinceEpoch(start)) !=
           nullptr;
  }

  std::shared_ptr<CPVREpgDatabase> m_database;

private:
  int m_savedTimeCorrection{0};
};

// A count of seconds is the assertion, not a rendered date: CDateTime renders through gmtime_r on
// POSIX, which is bound to time_t. The rendering is worth printing when one fails, though, since
// it names the year.
std::string AsText(const CDateTime& value)
{
  return value.IsValid() ? value.GetAsDBDateTime() : "invalid";
}

std::shared_ptr<CPVREpgInfoTag> MakeTag(int64_t startTime,
                                        int64_t endTime,
                                        const std::string& title,
                                        unsigned int broadcastId,
                                        const std::shared_ptr<CPVREpgChannelData>& channelData)
{
  EPG_TAG data{};
  data.iUniqueBroadcastId = broadcastId;
  data.iUniqueChannelId = CHANNEL_UID;
  data.strTitle = title.c_str();
  data.startTime = startTime;
  data.endTime = endTime;
  return std::make_shared<CPVREpgInfoTag>(data, CLIENT_ID, channelData, EPG_ID);
}

} // unnamed namespace

/*!
 The column holds a 64-bit count, so a far future time reads back as stored.
 */
TEST_F(TestEpgDatabase, ATagKeepsAFarFutureTime)
{
  const std::shared_ptr<CPVREpgInfoTag> tag{
      m_database->GetEpgTagByUniqueBroadcastID(EPG_ID, BROADCAST_UID)};

  ASSERT_NE(nullptr, tag);
  EXPECT_EQ(END, tag->EndAsUTC().GetAsSecondsSinceEpoch()) << AsText(tag->EndAsUTC());
  EXPECT_EQ(START, tag->StartAsUTC().GetAsSecondsSinceEpoch()) << AsText(tag->StartAsUTC());
}

/*!
 The write is the other half: a tag persisted with a far future time reads back as itself.
 */
TEST_F(TestEpgDatabase, APersistedTagKeepsAFarFutureTime)
{
  CPVREpgInfoTag written{nullptr, EPG_ID, CDateTime::FromSecondsSinceEpoch(PERSISTED_START),
                         CDateTime::FromSecondsSinceEpoch(PERSISTED_END), false};
  written.SetUniqueBroadcastID(PERSISTED_BROADCAST_UID);

  ASSERT_TRUE(m_database->QueuePersistQuery(written));
  ASSERT_TRUE(m_database->CommitInsertQueries());

  const std::shared_ptr<CPVREpgInfoTag> read{
      m_database->GetEpgTagByUniqueBroadcastID(EPG_ID, PERSISTED_BROADCAST_UID)};

  ASSERT_NE(nullptr, read);
  EXPECT_EQ(PERSISTED_END, read->EndAsUTC().GetAsSecondsSinceEpoch()) << AsText(read->EndAsUTC());
  EXPECT_EQ(PERSISTED_START, read->StartAsUTC().GetAsSecondsSinceEpoch())
      << AsText(read->StartAsUTC());
}

/*!
 A far future time is written into a query at the width the column holds, so it selects the row it
 names rather than one an overflow landed on.
 */
TEST_F(TestEpgDatabase, ATagIsFoundByAFarFutureStartTime)
{
  const std::shared_ptr<CPVREpgInfoTag> tag{
      m_database->GetEpgTagByStartTime(EPG_ID, CDateTime::FromSecondsSinceEpoch(START))};

  ASSERT_NE(nullptr, tag);
  EXPECT_EQ(END, tag->EndAsUTC().GetAsSecondsSinceEpoch()) << AsText(tag->EndAsUTC());
}

/*!
 The guide window is sized from the last end time.
 */
TEST_F(TestEpgDatabase, TheLastEndTimeIsNotWrapped)
{
  const CDateTime last{m_database->GetLastEndTime(EPG_ID)};

  EXPECT_EQ(END, last.GetAsSecondsSinceEpoch()) << AsText(last);
}

TEST_F(TestEpgDatabase, TheFirstAndLastDatesAreNotWrapped)
{
  const auto [first, last] = m_database->GetFirstAndLastEPGDate();

  EXPECT_EQ(START, first.GetAsSecondsSinceEpoch()) << AsText(first);
  EXPECT_EQ(END, last.GetAsSecondsSinceEpoch()) << AsText(last);
}

TEST_F(TestEpgDatabase, TheMaxEndTimeIsNotWrapped)
{
  const CDateTime maxEnd{
      m_database->GetMaxEndTime(EPG_ID, CDateTime::FromSecondsSinceEpoch(END + 1))};

  EXPECT_EQ(END, maxEnd.GetAsSecondsSinceEpoch()) << AsText(maxEnd);
}

TEST_F(TestEpgDatabase, TheMinStartTimeIsNotWrapped)
{
  const CDateTime minStart{
      m_database->GetMinStartTime(EPG_ID, CDateTime::FromSecondsSinceEpoch(START - 1))};

  EXPECT_EQ(START, minStart.GetAsSecondsSinceEpoch()) << AsText(minStart);
}

/*!
 A tag starting before the range and reaching into it is deleted, its neighbours are not.
 */
TEST_F(TestEpgDatabase, ADeleteByRangeRemovesATagReachingIntoIt)
{
  ASSERT_TRUE(InsertTag(START - 3600, START));
  ASSERT_TRUE(InsertTag(END, END + 3600));

  ASSERT_TRUE(DeleteTagsByMinEndMaxStartTime(START + 1800, START + 2700));

  EXPECT_FALSE(HasTagAt(START));
  EXPECT_TRUE(HasTagAt(START - 3600));
  EXPECT_TRUE(HasTagAt(END));
}

/*!
 The bounds are inclusive, so a tag ending exactly at the minimum end time is deleted.
 */
TEST_F(TestEpgDatabase, ADeleteByRangeRemovesATagEndingAtTheMinimumEndTime)
{
  ASSERT_TRUE(InsertTag(START - 3600, START));

  ASSERT_TRUE(DeleteTagsByMinEndMaxStartTime(START, START));

  EXPECT_FALSE(HasTagAt(START - 3600));
  EXPECT_FALSE(HasTagAt(START));
}

/*!
 Outdated tags are deleted for all EPGs at once; a tag ending exactly at the given time stays.
 */
TEST_F(TestEpgDatabase, ADeleteByEndTimeRemovesTheOutdatedTagsOfAllEpgs)
{
  constexpr int OTHER_EPG_ID = EPG_ID + 1;

  ASSERT_TRUE(InsertTag(START - 7200, START - 3600));
  ASSERT_TRUE(InsertTag(START - 3600, START));
  ASSERT_TRUE(InsertTag(START - 7200, START - 1, OTHER_EPG_ID));
  ASSERT_TRUE(InsertTag(START, END, OTHER_EPG_ID));

  ASSERT_TRUE(m_database->DeleteEpgTags(CDateTime::FromSecondsSinceEpoch(START)));

  EXPECT_FALSE(HasTagAt(START - 7200));
  EXPECT_TRUE(HasTagAt(START - 3600));
  EXPECT_TRUE(HasTagAt(START));
  EXPECT_FALSE(HasTagAt(START - 7200, OTHER_EPG_ID));
  EXPECT_TRUE(HasTagAt(START, OTHER_EPG_ID));
}

/*!
 The delete works in slices of the end time; none may be left out, also not after a gap.
 */
TEST_F(TestEpgDatabase, ADeleteByEndTimeRemovesOutdatedTagsOfManyDays)
{
  constexpr int64_t HOUR = 3600;
  constexpr int HOURS = 72;

  for (int hour = 1; hour <= HOURS; ++hour)
    ASSERT_TRUE(InsertTag(START - hour * HOUR, START - (hour - 1) * HOUR));
  ASSERT_TRUE(InsertTag(START - 1000 * HOUR, START - 999 * HOUR));

  ASSERT_TRUE(m_database->DeleteEpgTags(CDateTime::FromSecondsSinceEpoch(START)));

  EXPECT_FALSE(HasTagAt(START - 1000 * HOUR));
  for (int hour = 2; hour <= HOURS; ++hour)
    EXPECT_FALSE(HasTagAt(START - hour * HOUR)) << hour;
  EXPECT_TRUE(HasTagAt(START - HOUR)); // ends exactly at the given time
  EXPECT_TRUE(HasTagAt(START));
}

/*!
 A stop is noticed between two slices; the next delete removes the rest.
 */
TEST_F(TestEpgDatabase, ADeleteByEndTimeCanBeStoppedAndContinued)
{
  constexpr int64_t DAY = 24 * 3600;

  ASSERT_TRUE(InsertTag(START - 3 * DAY, START - 3 * DAY + 1800));
  ASSERT_TRUE(InsertTag(START - 2 * DAY, START - 2 * DAY + 1800));

  const CDateTime maxEndTime{CDateTime::FromSecondsSinceEpoch(START)};
  int calls = 0;
  EXPECT_FALSE(m_database->DeleteEpgTags(maxEndTime, [&calls] { return ++calls > 1; }));

  EXPECT_FALSE(HasTagAt(START - 3 * DAY));
  EXPECT_TRUE(HasTagAt(START - 2 * DAY));

  EXPECT_TRUE(m_database->DeleteEpgTags(maxEndTime, [] { return false; }));

  EXPECT_FALSE(HasTagAt(START - 2 * DAY));
  EXPECT_TRUE(HasTagAt(START));
}

/*!
 An empty table is not an error, but a failed query is.
 */
TEST_F(TestEpgDatabase, ADeleteByEndTimeSucceedsWithoutTags)
{
  ASSERT_TRUE(m_database->ExecuteQuery("DELETE FROM epgtags;"));
  EXPECT_TRUE(m_database->DeleteEpgTags(CDateTime::FromSecondsSinceEpoch(START)));
}

TEST_F(TestEpgDatabase, ADeleteByEndTimeFailsWithoutAConnection)
{
  m_database->Close();
  EXPECT_FALSE(m_database->DeleteEpgTags(CDateTime::FromSecondsSinceEpoch(START)));
}

/*!
 With no tag starting before the range, the tags starting inside it are still deleted.
 */
TEST_F(TestEpgDatabase, ADeleteByRangeBeforeTheFirstTagRemovesTagsStartingInIt)
{
  ASSERT_TRUE(DeleteTagsByMinEndMaxStartTime(START - 3600, START));

  EXPECT_FALSE(HasTagAt(START));
}

TEST_F(TestEpgDatabase, ABatchUpdateRefreshesAnUnsavedTagStartingAfterStoredTags)
{
  const auto channelData{std::make_shared<CPVREpgChannelData>(CLIENT_ID, CHANNEL_UID)};
  CPVREpgTagsContainer destination{EPG_ID, channelData, m_database};

  constexpr int64_t PENDING_START = END;
  constexpr int64_t PENDING_END = END + 1800;
  const auto pending{MakeTag(PENDING_START, PENDING_END, "Pending programme", 100, channelData)};
  ASSERT_TRUE(destination.UpdateEntry(pending));

  CPVREpgTagsContainer source{EPG_ID, channelData, nullptr};
  ASSERT_TRUE(
      source.UpdateEntry(MakeTag(START, END, "Far Future Programme", BROADCAST_UID, channelData)));
  ASSERT_TRUE(source.UpdateEntry(
      MakeTag(PENDING_START, PENDING_END, "Updated pending programme", 100, channelData)));

  ASSERT_TRUE(destination.UpdateEntries(source));

  EXPECT_EQ("Updated pending programme", pending->Title());
}

TEST_F(TestEpgDatabase, ABatchUpdateRefreshesAnUnsavedTagOverlappedByAnotherUnsavedTag)
{
  const auto channelData{std::make_shared<CPVREpgChannelData>(CLIENT_ID, CHANNEL_UID)};
  CPVREpgTagsContainer destination{EPG_ID, channelData, m_database};

  constexpr int64_t FIRST_START = START + 1800;
  constexpr int64_t FIRST_END = END + 1800;
  constexpr int64_t SECOND_START = END;
  constexpr int64_t SECOND_END = END + 1800;
  const auto first{MakeTag(FIRST_START, FIRST_END, "Pending programme", 100, channelData)};
  ASSERT_TRUE(destination.UpdateEntry(first));
  ASSERT_TRUE(destination.UpdateEntry(
      MakeTag(SECOND_START, SECOND_END, "Following pending programme", 101, channelData)));

  CPVREpgTagsContainer source{EPG_ID, channelData, nullptr};
  ASSERT_TRUE(source.UpdateEntry(
      MakeTag(FIRST_START, FIRST_END, "Updated pending programme", 100, channelData)));

  ASSERT_TRUE(destination.UpdateEntries(source));

  EXPECT_EQ("Updated pending programme", first->Title());
}
