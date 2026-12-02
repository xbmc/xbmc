/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "application/ApplicationPlayLists.h"
#include "interfaces/json-rpc/PlayerOperations.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/IMessageTarget.h"
#include "messaging/ThreadMessage.h"
#include "playlists/PlayListTypes.h"
#include "utils/Variant.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace JSONRPC;
using namespace KODI::MESSAGING;

namespace
{
//! Records the messages the playlist player would receive
class CRecordingPlayListPlayer : public IMessageTarget
{
public:
  int GetMessageMask() override { return TMSG_MASK_PLAYLISTPLAYER; }
  void OnApplicationMessage(ThreadMessage* msg) override { m_messages.push_back(*msg); }

  std::vector<ThreadMessage> m_messages;
};

//! A messenger of the test's own that handles each message as it is sent, as on the GUI thread
class CScopedMessenger
{
public:
  CScopedMessenger()
    : m_previous(CServiceBroker::GetAppMessenger()),
      m_messenger(std::make_shared<CApplicationMessenger>())
  {
    m_messenger->SetGUIThread(std::this_thread::get_id());
    m_messenger->RegisterReceiver(&m_playListPlayer);
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }

  ~CScopedMessenger()
  {
    if (m_previous)
    {
      CServiceBroker::RegisterAppMessenger(m_previous);
    }
    else
    {
      CServiceBroker::UnregisterAppMessenger();
    }
  }

  CRecordingPlayListPlayer m_playListPlayer;

private:
  std::shared_ptr<CApplicationMessenger> m_previous;
  std::shared_ptr<CApplicationMessenger> m_messenger;
};

//! A slideshow running for the scope, with no playlist playing
class CScopedSlideshow
{
public:
  CScopedSlideshow() { CServiceBroker::GetPlayLists()->SetSlideShowRunning(true); }
  ~CScopedSlideshow()
  {
    CServiceBroker::GetPlayLists()->SetSlideShowRunning(false);
    CServiceBroker::GetPlayLists()->Reset();
  }
};

CVariant Named(const char* playlist)
{
  CVariant params(CVariant::VariantTypeObject);
  params["playlist"] = playlist;
  return params;
}

CVariant Properties(std::initializer_list<const char*> names)
{
  CVariant params(CVariant::VariantTypeObject);
  params["properties"] = CVariant(CVariant::VariantTypeArray);
  for (const char* name : names)
    params["properties"].push_back(name);
  return params;
}
} // namespace

TEST(TestPlayerTargets, AVerbOnThePlayerFailsWhenTheNamedPlayListIsIdle)
{
  CVariant result;
  EXPECT_EQ(FailedToExecute, CPlayerOperations::Stop(Named("audio"), result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
  EXPECT_EQ("audio", result["target"]["playlist"].asString());
}

//! \brief With nothing playing, a verb that cannot act says so rather than blaming the media
TEST(TestPlayerTargets, AVerbFailsForNothingPlayingWhenNothingPlays)
{
  CVariant params(CVariant::VariantTypeObject);
  params["value"]["seconds"] = 10;

  CVariant result;
  EXPECT_EQ(FailedToExecute, CPlayerOperations::Seek(params, result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
  EXPECT_FALSE(result.isMember("target"));
}

//! \brief Chapters asked of a playlist that is not playing fail as the other verbs do
TEST(TestPlayerTargets, ChaptersOfAnIdlePlaylistAreNothingPlaying)
{
  CVariant result;
  EXPECT_EQ(FailedToExecute, CPlayerOperations::GetChapters(Named("audio"), result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
}

class TestPlayerTargetParameter : public JSONServiceDescriptionTestBase
{
};

/*!
 \brief A playlist the caller does not name reaches the handler as "playing"

 The validator fills an omitted parameter with its default, and the first value of an enum
 without one, so a target that named a playlist first would name it for every call that names
 none.
 */
TEST_F(TestPlayerTargetParameter, AnOmittedPlaylistIsPlaying)
{
  AddShippedServiceDescription();

  int checked = 0;
  for (const auto& [name, method] : ShippedMethods())
  {
    if (name.rfind("Player.", 0) != 0 || Param(method, "playlist") == nullptr)
      continue;

    // a call with a required parameter cannot be made without naming something
    bool hasRequired = false;
    for (const auto& [param, descriptor] : Params(method))
      hasRequired = hasRequired || descriptor["required"].asBoolean();
    if (hasRequired)
      continue;

    ++checked;
    CVariant output;
    ASSERT_EQ(OK, Call(name.c_str(), "{}", output)) << name << ": " << ToJson(output);
    EXPECT_EQ("playing", output["playlist"].asString()) << name;
  }
  EXPECT_GT(checked, 0);

  CVariant output;
  ASSERT_EQ(OK, Call("Player.Stop", R"({"playlist": "audio"})", output));
  EXPECT_EQ("audio", output["playlist"].asString());
  ASSERT_EQ(OK, Call("Player.Stop", R"({"playlist": "picture"})", output));
  EXPECT_EQ("picture", output["playlist"].asString());
}

//! \brief The picture playlist names the slideshow, which is not running
TEST(TestPlayerTargets, AVerbOnAnIdleSlideshowIsNothingPlaying)
{
  CVariant result;
  EXPECT_EQ(FailedToExecute, CPlayerOperations::Stop(Named("picture"), result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
  EXPECT_EQ("picture", result["target"]["playlist"].asString());
}

//! \brief An idle player refuses what only playback can answer rather than answering defaults
TEST(TestPlayerTargets, APlaybackPropertyIsNothingPlayingWhenNothingPlays)
{
  CVariant result;
  EXPECT_EQ(FailedToExecute,
            CPlayerOperations::GetProperties(Properties({"hasMedia", "speed", "type"}), result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
  EXPECT_FALSE(result.isMember("target"));
}

TEST(TestPlayerTargets, APlaybackPropertyOfAnIdleNamedPlayListIsNothingPlaying)
{
  CVariant params = Properties({"speed"});
  params["playlist"] = "audio";

  CVariant result;
  EXPECT_EQ(FailedToExecute, CPlayerOperations::GetProperties(params, result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
  EXPECT_EQ("audio", result["target"]["playlist"].asString());
}

TEST(TestPlayerTargets, HasMediaAnswersWhenNothingPlays)
{
  CVariant result;
  ASSERT_EQ(OK, CPlayerOperations::GetProperties(Properties({"hasMedia"}), result));
  EXPECT_FALSE(result["hasMedia"].asBoolean(true));
}

TEST(TestPlayerTargets, HasMediaIsTrueForARunningSlideshow)
{
  const auto playLists = CServiceBroker::GetPlayLists();
  playLists->SetSlideShowRunning(true);

  CVariant result;
  EXPECT_EQ(OK, CPlayerOperations::GetProperties(Properties({"hasMedia", "type"}), result));
  EXPECT_TRUE(result["hasMedia"].asBoolean());
  EXPECT_EQ("picture", result["type"].asString());

  CVariant params = Properties({"hasMedia"});
  params["playlist"] = "audio";
  EXPECT_EQ(OK, CPlayerOperations::GetProperties(params, result));
  EXPECT_FALSE(result["hasMedia"].asBoolean(true));

  playLists->SetSlideShowRunning(false);
}

TEST(TestPlayerTargets, TheItemIsNothingPlayingWhenNothingPlays)
{
  CVariant result;
  EXPECT_EQ(FailedToExecute,
            CPlayerOperations::GetItem(CVariant(CVariant::VariantTypeObject), result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
}

//! \brief JSON writes 0 and 0.0 alike, so a whole-number offset is still a number
TEST(TestPlayerTargets, AWholeNumberOffsetIsTheSameNumber)
{
  CVariant params(CVariant::VariantTypeObject);
  CVariant result;
  params["offset"] = 0.0;
  const JSONRPC_STATUS asDouble{CPlayerOperations::SetAudioDelay(params, result)};
  params["offset"] = 0;
  result = CVariant();
  EXPECT_EQ(asDouble, CPlayerOperations::SetAudioDelay(params, result));
  EXPECT_NE(InvalidParams, asDouble);
}

//! \brief "video" names the video playlist even while a slideshow shows over it
TEST(TestPlayerTargets, GoToTheVideoPlaylistMovesItBesideASlideshow)
{
  CScopedSlideshow slideshow;
  CScopedMessenger messenger;

  CVariant params = Named("video");
  params["to"] = 1;
  CVariant result;
  ASSERT_EQ(ACK, CPlayerOperations::GoTo(params, result)) << ToJson(result);

  params["to"] = "next";
  ASSERT_EQ(ACK, CPlayerOperations::GoTo(params, result)) << ToJson(result);

  const std::vector<ThreadMessage>& sent = messenger.m_playListPlayer.m_messages;
  ASSERT_EQ(2u, sent.size());
  EXPECT_EQ(static_cast<uint32_t>(TMSG_PLAYLISTPLAYER_PLAY), sent[0].dwMessage);
  EXPECT_EQ(1, sent[0].param1);
  EXPECT_EQ(static_cast<int>(KODI::PLAYLIST::Video), sent[0].param2);
  EXPECT_EQ(static_cast<uint32_t>(TMSG_PLAYLISTPLAYER_NEXT), sent[1].dwMessage);
  EXPECT_EQ(static_cast<int>(KODI::PLAYLIST::Video), sent[1].param1);
}

//! \brief With no player, a video stream cannot be chosen because nothing plays, as for audio
TEST(TestPlayerTargets, AVideoStreamWithNoPlayerIsNothingPlaying)
{
  CScopedSlideshow slideshow;
  CServiceBroker::GetPlayLists()->SetPlayingType(KODI::PLAYLIST::Video);

  CVariant params(CVariant::VariantTypeObject);
  params["stream"] = 0;
  CVariant result;
  EXPECT_EQ(FailedToExecute, CPlayerOperations::SetVideoStream(params, result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());

  result = CVariant();
  EXPECT_EQ(FailedToExecute, CPlayerOperations::SetAudioStream(params, result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
}

//! \brief Geometry stated with a Player.Open that is refused is not left for whatever plays next
TEST(TestPlayerTargets, ARefusedOpenLeavesNoGeometryArmed)
{
  const auto geometry{
      CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()};
  ASSERT_NE(nullptr, geometry);

  CVariant params(CVariant::VariantTypeObject);
  params["item"]["playlist"] = "no-such-playlist";
  params["options"]["geometry"]["raster"] = 2.4;
  CVariant result;
  ASSERT_EQ(InvalidParams, CPlayerOperations::Open(params, result));

  // opening a file is what takes up whatever is armed
  geometry->SetFileInputs({});
  EXPECT_FALSE(geometry->GetOverrides().Any());
}
