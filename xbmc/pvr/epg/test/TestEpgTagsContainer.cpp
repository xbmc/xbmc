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
constexpr int CLIENT_ID = 1;
constexpr int CHANNEL_UID = 1;
constexpr int64_t START = 1767225600; // 2026-01-01 00:00:00 UTC
constexpr int64_t EVENT_LENGTH = 1800;

class TestEpgTagsContainer : public ::testing::Test
{
protected:
  void SetUp() override
  {
    auto& correction{
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iPVRTimeCorrection};
    m_savedTimeCorrection = correction;
    correction = 0;

    DatabaseSettings settings;
    settings.type = "sqlite3";
    settings.host = CSpecialProtocol::TranslatePath("special://temp/");

    m_database = std::make_shared<CPVREpgDatabase>();
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
              m_database->Connect("TestEpgTagsContainer", settings, true));
    ASSERT_TRUE(m_database->ExecuteQuery("DELETE FROM epgtags;"));
  }

  void TearDown() override
  {
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iPVRTimeCorrection =
        m_savedTimeCorrection;
  }

  void SeedTags(int count) const
  {
    std::string sql =
        "INSERT INTO epgtags (idEpg, iBroadcastUid, iStartTime, iEndTime, sTitle) VALUES";
    for (int i = 0; i < count; ++i)
    {
      if (i != 0)
        sql += ',';
      sql += StringUtils::Format("({}, {}, {}, {}, 'Programme {}')", EPG_ID, i + 1, TagStart(i),
                                 TagEnd(i), i);
    }
    sql += ';';
    ASSERT_TRUE(m_database->ExecuteQuery(sql));
  }

  static int64_t TagStart(int index) { return START + index * EVENT_LENGTH; }
  static int64_t TagEnd(int index) { return TagStart(index) + EVENT_LENGTH; }

  static std::shared_ptr<CPVREpgInfoTag> MakeTagAt(
      int64_t startTime,
      int64_t endTime,
      const std::shared_ptr<CPVREpgChannelData>& channelData,
      const std::string& title,
      unsigned int broadcastId)
  {
    EPG_TAG data{};
    data.iUniqueBroadcastId = broadcastId;
    data.iUniqueChannelId = CHANNEL_UID;
    data.strTitle = title.c_str();
    data.startTime = startTime;
    data.endTime = endTime;
    return std::make_shared<CPVREpgInfoTag>(data, CLIENT_ID, channelData, EPG_ID);
  }

  static std::shared_ptr<CPVREpgInfoTag> MakeTag(
      int index, const std::shared_ptr<CPVREpgChannelData>& channelData)
  {
    return MakeTagAt(TagStart(index), TagEnd(index), channelData,
                     StringUtils::Format("Programme {}", index), index + 1);
  }

  std::shared_ptr<CPVREpgDatabase> m_database;

private:
  int m_savedTimeCorrection{0};
};
} // unnamed namespace

TEST_F(TestEpgTagsContainer, BatchUpdateUsesDatabaseTagsWithMatchingStartTimes)
{
  SeedTags(10);

  const auto channelData{std::make_shared<CPVREpgChannelData>(CLIENT_ID, CHANNEL_UID)};
  CPVREpgTagsContainer destination{EPG_ID, channelData, m_database};
  CPVREpgTagsContainer source{EPG_ID, channelData, nullptr};
  for (const int index : {0, 5, 9})
  {
    source.UpdateEntry(MakeTagAt(TagStart(index), TagEnd(index), channelData,
                                 StringUtils::Format("Updated programme {}", index), index + 1));
  }

  ASSERT_TRUE(destination.UpdateEntries(source));

  for (const int index : {0, 5, 9})
  {
    const auto tag{destination.GetTag(CDateTime::FromSecondsSinceEpoch(TagStart(index)))};
    ASSERT_NE(nullptr, tag);
    EXPECT_EQ(StringUtils::Format("Updated programme {}", index), tag->Title());
    EXPECT_GT(tag->DatabaseID(), 0);
  }
}

TEST_F(TestEpgTagsContainer, BatchUpdateUsesAPendingTagMergedIntoTheDatabaseResults)
{
  SeedTags(5);

  const auto channelData{std::make_shared<CPVREpgChannelData>(CLIENT_ID, CHANNEL_UID)};
  CPVREpgTagsContainer destination{EPG_ID, channelData, m_database};

  const int64_t pendingStart{TagStart(1) + EVENT_LENGTH / 2};
  const int64_t pendingEnd{pendingStart + EVENT_LENGTH};
  const auto pending{MakeTagAt(pendingStart, pendingEnd, channelData, "Pending programme", 100)};
  ASSERT_TRUE(destination.UpdateEntry(pending));

  CPVREpgTagsContainer source{EPG_ID, channelData, nullptr};
  source.UpdateEntry(
      MakeTagAt(pendingStart, pendingEnd, channelData, "Updated pending programme", 100));
  source.UpdateEntry(MakeTag(4, channelData));

  ASSERT_TRUE(destination.UpdateEntries(source));

  EXPECT_EQ("Updated pending programme", pending->Title());
  EXPECT_EQ(pending, destination.GetTag(CDateTime::FromSecondsSinceEpoch(pendingStart)));
}

TEST_F(TestEpgTagsContainer, BatchUpdateFindsDatabaseTagsWhenConflictResolutionBreaksStartOrder)
{
  SeedTags(3);

  const auto channelData{std::make_shared<CPVREpgChannelData>(CLIENT_ID, CHANNEL_UID)};
  CPVREpgTagsContainer destination{EPG_ID, channelData, m_database};

  const int64_t invertedStart{TagStart(2) + EVENT_LENGTH / 2};
  const int64_t invertedEnd{TagStart(1) + EVENT_LENGTH / 2};
  ASSERT_LT(invertedEnd, invertedStart);
  ASSERT_TRUE(destination.UpdateEntry(
      MakeTagAt(invertedStart, invertedEnd, channelData, "Inverted programme", 100)));

  CPVREpgTagsContainer source{EPG_ID, channelData, nullptr};
  // Include an earlier event so conflict resolution processes the inverted pending tag.
  source.UpdateEntry(MakeTag(0, channelData));
  source.UpdateEntry(MakeTagAt(TagStart(2), TagEnd(2), channelData, "Updated programme 2", 3));

  ASSERT_TRUE(destination.UpdateEntries(source));

  const auto tag{destination.GetTag(CDateTime::FromSecondsSinceEpoch(TagStart(2)))};
  ASSERT_NE(nullptr, tag);
  EXPECT_EQ("Updated programme 2", tag->Title());
  EXPECT_GT(tag->DatabaseID(), 0);
}
