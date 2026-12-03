/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "interfaces/AnnouncementEvents.h"
#include "interfaces/AnnouncementMessages.h"
#include "interfaces/json-rpc/IJSONRPCAnnouncer.h"
#include "interfaces/json-rpc/test/JSONRPCTestUtils.h"
#include "utils/JSONVariantParser.h"
#include "utils/Variant.h"
#include "video/VideoInfoTag.h"

#include <chrono>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

using namespace JSONRPC;
using namespace ANNOUNCEMENT;
using namespace std::chrono_literals;

namespace
{
class CTestAnnouncer : public IJSONRPCAnnouncer
{
public:
  static CVariant Notification(const Announcement& announcement)
  {
    CVariant notification;
    CJSONVariantParser::Parse(AnnouncementToJSONRPC(announcement, true), notification);
    return notification;
  }

  static std::string Text(const Announcement& announcement)
  {
    return AnnouncementToJSONRPC(announcement, true);
  }
};

class TestAnnouncementToJSONRPC : public JSONServiceDescriptionTestBase
{
public:
  void SetUp() override
  {
    JSONServiceDescriptionTestBase::SetUp();
    for (const char* const entry : JSONRPC_SERVICE_NOTIFICATIONS)
      CJSONServiceDescription::AddNotification(entry);
  }
};

//! Every notification an event of \p Event is announced as, before JSON-RPC renames any.
template<typename Event>
void AddAnnounced(std::set<std::string>& announced)
{
  using Variant = typename Event::variant;
  const std::string flag{ANNOUNCEMENT::AnnouncementFlagToString(Event::FLAG)};
  [&]<size_t... Index>(std::index_sequence<Index...>)
  {
    (announced.insert(flag + "." + std::variant_alternative_t<Index, Variant>::MESSAGE), ...);
  }(std::make_index_sequence<std::variant_size_v<Variant>>{});
}

constexpr auto VIDEO = KODI::MEDIA::Streams::Video;

//! A video item of the given kind, in the library under \p id when it is positive
std::shared_ptr<const CFileItem> VideoItem(const std::string& kind, int id = -1)
{
  auto item = std::make_shared<CFileItem>("/videos/item.mkv", false);
  item->GetVideoInfoTag()->m_type = kind;
  item->GetVideoInfoTag()->m_iDbId = id;
  return item;
}
} // unnamed namespace

TEST_F(TestAnnouncementToJSONRPC, APauseIsASpeedChange)
{
  const CVariant notification =
      CTestAnnouncer::Notification(PlayerEvent{EVENT::PLAYER::Pause{VideoItem("movie"), VIDEO}});

  EXPECT_EQ("Player.OnPropertiesChanged", notification["method"].asString());
  const CVariant& data = notification["params"]["data"];
  EXPECT_EQ(0, data["properties"]["speed"].asInteger());
  EXPECT_EQ("video", data["player"]["players"][0].asString());
  EXPECT_FALSE(data.isMember("item"));
}

TEST_F(TestAnnouncementToJSONRPC, AResumeAndASpeedChangeAreSpeedChanges)
{
  const CVariant resume =
      CTestAnnouncer::Notification(PlayerEvent{EVENT::PLAYER::Resume{VideoItem("movie"), VIDEO}});

  EXPECT_EQ("Player.OnPropertiesChanged", resume["method"].asString());
  EXPECT_EQ(1, resume["params"]["data"]["properties"]["speed"].asInteger());

  const CVariant speedChanged = CTestAnnouncer::Notification(
      PlayerEvent{EVENT::PLAYER::SpeedChanged{VideoItem("movie"), 2, VIDEO}});

  EXPECT_EQ("Player.OnPropertiesChanged", speedChanged["method"].asString());
  EXPECT_EQ(2, speedChanged["params"]["data"]["properties"]["speed"].asInteger());
}

TEST_F(TestAnnouncementToJSONRPC, ASeekIsATimeChange)
{
  const CVariant notification = CTestAnnouncer::Notification(
      PlayerEvent{EVENT::PLAYER::Seek{VideoItem("movie"), 1, 720000ms, 30000ms, VIDEO}});

  EXPECT_EQ("Player.OnPropertiesChanged", notification["method"].asString());
  const CVariant& properties = notification["params"]["data"]["properties"];
  EXPECT_EQ(12, properties["time"]["minutes"].asInteger());
  EXPECT_FALSE(properties.isMember("speed"));
}

TEST_F(TestAnnouncementToJSONRPC, AnEventKeepsItsName)
{
  const CVariant notification =
      CTestAnnouncer::Notification(PlayerEvent{EVENT::PLAYER::Play{VideoItem("movie"), 1, VIDEO}});

  EXPECT_EQ("Player.OnPlay", notification["method"].asString());
  EXPECT_EQ("movie", notification["params"]["data"]["item"]["type"].asString());
}

TEST_F(TestAnnouncementToJSONRPC, AnEventWithoutAPlayerGainsNone)
{
  const CVariant notification = CTestAnnouncer::Notification(
      PlayerEvent{EVENT::PLAYER::Stop{VideoItem("movie"), false, std::nullopt}});

  EXPECT_EQ("Player.OnStop", notification["method"].asString());
  EXPECT_FALSE(notification["params"]["data"].isMember("player"));
}

TEST_F(TestAnnouncementToJSONRPC, AnUpdatedLibraryItemIsThatItemsPropertiesChanging)
{
  const CVariant notification = CTestAnnouncer::Notification(
      VideoLibraryEvent{EVENT::LIBRARY::Update{.type = KODI::MEDIA::TYPE::MOVIE, .id = 7}});

  EXPECT_EQ("VideoLibrary.OnItemPropertiesChanged", notification["method"].asString());
  const CVariant& changed = notification["params"]["data"];
  EXPECT_EQ("movie", changed["item"]["kind"].asString());
  EXPECT_EQ(7, changed["item"]["id"].asInteger());
  EXPECT_FALSE(changed.isMember("properties"));
  EXPECT_FALSE(changed.isMember("id"));
  EXPECT_FALSE(changed.isMember("type"));
}

TEST_F(TestAnnouncementToJSONRPC, AnItemsPlayCountIsCarriedUnderItsPropertyName)
{
  const CVariant notification =
      CTestAnnouncer::Notification(VideoLibraryEvent{EVENT::LIBRARY::Update{
          .item = VideoItem("episode", 12), .transaction = true, .playCount = 1}});

  const CVariant& changed = notification["params"]["data"];
  EXPECT_EQ("episode", changed["item"]["kind"].asString());
  EXPECT_EQ(12, changed["item"]["id"].asInteger());
  EXPECT_EQ(1, changed["properties"]["playCount"].asInteger());
  EXPECT_TRUE(changed["transaction"].asBoolean());
  EXPECT_FALSE(changed.isMember("playcount"));
}

TEST_F(TestAnnouncementToJSONRPC, TheChangedPropertiesAnUpdateNamesAreCarried)
{
  CVariant properties;
  properties["title"] = "Retitled";

  const CVariant notification = CTestAnnouncer::Notification(AudioLibraryEvent{
      EVENT::LIBRARY::Update{.type = KODI::MEDIA::TYPE::SONG, .id = 3, .properties = properties}});

  EXPECT_EQ("AudioLibrary.OnItemPropertiesChanged", notification["method"].asString());
  const CVariant& changed = notification["params"]["data"];
  EXPECT_EQ("song", changed["item"]["kind"].asString());
  EXPECT_EQ("Retitled", changed["properties"]["title"].asString());
}

TEST_F(TestAnnouncementToJSONRPC, AnAddedItemIsItsOwnEvent)
{
  const CVariant movie = CTestAnnouncer::Notification(VideoLibraryEvent{
      EVENT::LIBRARY::Update{.item = VideoItem("movie", 9), .transaction = true, .added = true}});

  EXPECT_EQ("VideoLibrary.OnItemAdded", movie["method"].asString());
  const CVariant& added = movie["params"]["data"];
  EXPECT_EQ("movie", added["item"]["kind"].asString());
  EXPECT_EQ(9, added["item"]["id"].asInteger());
  EXPECT_TRUE(added["transaction"].asBoolean());
  EXPECT_FALSE(added.isMember("added"));
  EXPECT_FALSE(added.isMember("properties"));

  const CVariant notification = CTestAnnouncer::Notification(AudioLibraryEvent{
      EVENT::LIBRARY::Update{.type = KODI::MEDIA::TYPE::SONG, .id = 4, .added = true}});

  EXPECT_EQ("AudioLibrary.OnItemAdded", notification["method"].asString());
  EXPECT_EQ("song", notification["params"]["data"]["item"]["kind"].asString());
  EXPECT_FALSE(notification["params"]["data"].isMember("transaction"));
}

TEST_F(TestAnnouncementToJSONRPC, AnUpdateThatAddsNothingCarriesNoAddedMarker)
{
  const CVariant notification = CTestAnnouncer::Notification(
      VideoLibraryEvent{EVENT::LIBRARY::Update{.type = KODI::MEDIA::TYPE::EPISODE, .id = 5}});

  EXPECT_EQ("VideoLibrary.OnItemPropertiesChanged", notification["method"].asString());
  EXPECT_FALSE(notification["params"]["data"].isMember("added"));
}

TEST_F(TestAnnouncementToJSONRPC, AnUpdateToNoLibraryItemIsNotSent)
{
  // played from a file, so the library does not hold it
  EXPECT_TRUE(CTestAnnouncer::Text(VideoLibraryEvent{EVENT::LIBRARY::Update{
                                       .item = VideoItem("movie"), .playCount = 1}})
                  .empty());

  EXPECT_TRUE(CTestAnnouncer::Text(VideoLibraryEvent{EVENT::LIBRARY::Update{}}).empty());
  EXPECT_TRUE(
      CTestAnnouncer::Text(VideoLibraryEvent{EVENT::LIBRARY::Update{.added = true}}).empty());
}

TEST_F(TestAnnouncementToJSONRPC, ARemovedLibraryItemIsOnItemRemoved)
{
  const CVariant movie = CTestAnnouncer::Notification(VideoLibraryEvent{
      EVENT::LIBRARY::Remove{.type = KODI::MEDIA::TYPE::MOVIE, .id = 7, .transaction = true}});

  EXPECT_EQ("VideoLibrary.OnItemRemoved", movie["method"].asString());
  const CVariant& removed = movie["params"]["data"];
  EXPECT_EQ("movie", removed["item"]["kind"].asString());
  EXPECT_EQ(7, removed["item"]["id"].asInteger());
  EXPECT_TRUE(removed["transaction"].asBoolean());
  EXPECT_FALSE(removed.isMember("id"));
  EXPECT_FALSE(removed.isMember("type"));
  EXPECT_FALSE(removed.isMember("properties"));

  const CVariant notification = CTestAnnouncer::Notification(
      AudioLibraryEvent{EVENT::LIBRARY::Remove{.type = KODI::MEDIA::TYPE::SONG, .id = 4}});

  EXPECT_EQ("AudioLibrary.OnItemRemoved", notification["method"].asString());
  EXPECT_EQ("song", notification["params"]["data"]["item"]["kind"].asString());
  EXPECT_FALSE(notification["params"]["data"].isMember("transaction"));
}

TEST_F(TestAnnouncementToJSONRPC, ANotificationNamingNoLibraryItemIsNotSent)
{
  EXPECT_TRUE(CTestAnnouncer::Text(VideoLibraryEvent{EVENT::LIBRARY::Remove{
                                       .type = KODI::MEDIA::TYPE::MOVIE, .id = -1}})
                  .empty());

  // a movie's version is an asset of the movie, not an item a client can address
  EXPECT_TRUE(CTestAnnouncer::Text(VideoLibraryEvent{EVENT::LIBRARY::Remove{
                                       .type = KODI::MEDIA::TYPE::VIDEO_VERSION, .id = 12}})
                  .empty());
  EXPECT_TRUE(CTestAnnouncer::Text(VideoLibraryEvent{EVENT::LIBRARY::Update{
                                       .type = KODI::MEDIA::TYPE::VIDEO_VERSION, .id = 12}})
                  .empty());

  EXPECT_TRUE(CTestAnnouncer::Text(AudioLibraryEvent{EVENT::LIBRARY::Remove{
                                       .type = KODI::MEDIA::TYPE::MOVIE, .id = 12}})
                  .empty());
}

TEST_F(TestAnnouncementToJSONRPC, APlaylistRemovalKeepsItsEvent)
{
  const CVariant notification = CTestAnnouncer::Notification(
      PlaylistEvent{EVENT::PLAYLIST::Remove{KODI::PLAYLIST::Type::Video, 2}});

  EXPECT_EQ("Playlist.OnRemove", notification["method"].asString());
  EXPECT_EQ(2, notification["params"]["data"]["position"].asInteger());
}

TEST_F(TestAnnouncementToJSONRPC, AnAnnouncementTheSchemaDoesNotDeclareIsNotSent)
{
  EXPECT_EQ("", CTestAnnouncer::Text(GUIEvent{EVENT::GUI::WindowFocused{}}));
}

TEST_F(TestAnnouncementToJSONRPC, AnOtherAnnouncementIsSentUnderItsOwnName)
{
  const CVariant notification =
      CTestAnnouncer::Notification(OtherEvent{"xbmc", "MyAddonEvent", CVariant{"hello"}});

  EXPECT_EQ("Other.MyAddonEvent", notification["method"].asString());
}

TEST_F(TestAnnouncementToJSONRPC, EveryDeclaredNotificationIsOneKodiSends)
{
  std::set<std::string> announced;
  AddAnnounced<ANNOUNCEMENT::PlayerEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::PlaylistEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::GUIEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::SystemEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::VideoLibraryEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::AudioLibraryEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::InputEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::PVREvent>(announced);
  AddAnnounced<ANNOUNCEMENT::InfoEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::SourcesEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::FilesEvent>(announced);
  AddAnnounced<ANNOUNCEMENT::SettingsEvent>(announced);
  // what a library item's update and removal are sent as
  for (const char* library : {"VideoLibrary.", "AudioLibrary."})
  {
    for (const char* message :
         {ANNOUNCEMENT::MESSAGE::ON_ITEM_ADDED, ANNOUNCEMENT::MESSAGE::ON_ITEM_PROPERTIES_CHANGED,
          ANNOUNCEMENT::MESSAGE::ON_ITEM_REMOVED})
      announced.insert(std::string(library) + message);
  }

  const auto declared{
      ShippedDefinitions(JSONRPC_SERVICE_NOTIFICATIONS, std::size(JSONRPC_SERVICE_NOTIFICATIONS))};
  ASSERT_EQ(std::size(JSONRPC_SERVICE_NOTIFICATIONS), declared.size());
  for (const auto& [name, definition] : declared)
    EXPECT_TRUE(announced.contains(name)) << name << " is declared but no event is announced as it";
}
