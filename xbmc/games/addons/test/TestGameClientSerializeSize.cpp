/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "cores/RetroPlayer/streams/IStreamManager.h"
#include "games/addons/GameClient.h"
#include "utils/XBMCTinyXML2.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace KODI;
using namespace KODI::GAME;

namespace
{
// Explicit instantiation allows the fixture to access members without production test hooks.
template<typename Tag, typename Tag::Type member>
struct TestMemberAccess
{
  friend typename Tag::Type GetMember(Tag) { return member; }
};

template<typename Tag, typename Object>
decltype(auto) TestMember(Object& object)
{
  return object.*GetMember(Tag{});
}

struct ClientPlaying
{
  using Type = std::atomic_bool CGameClient::*;
  friend Type GetMember(ClientPlaying);
};
template struct TestMemberAccess<ClientPlaying, &CGameClient::m_bIsPlaying>;

struct ClientFrameRun
{
  using Type = std::atomic_bool CGameClient::*;
  friend Type GetMember(ClientFrameRun);
};
template struct TestMemberAccess<ClientFrameRun, &CGameClient::m_hasFrameRun>;

struct ClientInitializeGameplay
{
  using Type = bool (CGameClient::*)(const std::string&,
                                     const std::string&,
                                     RETRO::IStreamManager&,
                                     IGameInputCallback*);
  friend Type GetMember(ClientInitializeGameplay);
};
template struct TestMemberAccess<ClientInitializeGameplay, &CGameClient::InitializeGameplay>;

struct ClientSetSerializationQuirks
{
  using Type = void (*)(KODI_HANDLE, uint64_t);
  friend Type GetMember(ClientSetSerializationQuirks);
};
template struct TestMemberAccess<ClientSetSerializationQuirks,
                                 &CGameClient::cb_set_serialization_quirks>;

struct SizeCore
{
  size_t size{0};
  unsigned int sizeCalls{0};
};

SizeCore& Core(const AddonInstance_Game* instance)
{
  return *static_cast<SizeCore*>(instance->toAddon->addonInstance);
}

class TestStreams : public RETRO::IStreamManager
{
public:
  RETRO::StreamPtr CreateStream(RETRO::StreamType) override { return {}; }
  void CloseStream(RETRO::StreamPtr) override {}
  void SetVideoFps(float) override {}
  RETRO::HwProcedureAddress GetHwProcedureAddress(const char*) override { return nullptr; }
  bool HasHardwareRendering() const override { return false; }
};
} // namespace

namespace KODI::GAME
{
class TestGameClientSerializeSize : public testing::Test
{
protected:
  void SetUp() override
  {
    CXBMCTinyXML2 xml;
    const std::string addonXml = R"(<addon id="game.test.size" name="Size test" version="1.0.0">
      <extension point="kodi.gameclient" library="test.so">
        <extensions>bin</extensions>
      </extension>
      <extension point="kodi.addon.metadata"><platform>all</platform></extension>
    </addon>)";
    ASSERT_TRUE(xml.Parse(addonXml));
    const auto info =
        ADDON::CAddonInfoBuilder::Generate(xml.RootElement(), ADDON::RepositoryDirInfo{});
    ASSERT_NE(info, nullptr);
    m_client = std::make_unique<CGameClient>(info);
    auto* callbacks = m_client->GetInstanceInterface()->toAddon;
    callbacks->addonInstance = &m_core;
    callbacks->SerializeSize = [](const AddonInstance_Game* game)
    {
      ++Core(game).sizeCalls;
      return Core(game).size;
    };
  }

  void TearDown() override
  {
    if (m_client)
      TestMember<ClientPlaying>(*m_client) = false;
  }

  void SetSerializationQuirks(uint64_t quirks)
  {
    GetMember(ClientSetSerializationQuirks{})(m_client.get(), quirks);
  }

  bool InitializeGameplay()
  {
    auto* callbacks = m_client->GetInstanceInterface()->toAddon;
    callbacks->RequiresGameLoop = [](const AddonInstance_Game*) { return true; };
    callbacks->GetGameTiming = [](const AddonInstance_Game*, game_system_timing* timing)
    {
      timing->fps = 60.0;
      timing->sample_rate = 44100.0;
      return GAME_ERROR_NO_ERROR;
    };
    callbacks->GetRegion = [](const AddonInstance_Game*) { return GAME_REGION_NTSC; };
    callbacks->GetMemory = [](const AddonInstance_Game*, GAME_MEMORY, uint8_t** data, size_t* size)
    {
      *data = nullptr;
      *size = 0;
      return GAME_ERROR_NO_ERROR;
    };
    TestStreams streams;
    return (m_client.get()->*GetMember(ClientInitializeGameplay{}))("game.bin", "game.bin", streams,
                                                                    nullptr);
  }

  void StartPlaying()
  {
    TestMember<ClientPlaying>(*m_client) = true;
    TestMember<ClientFrameRun>(*m_client) = true;
  }

  SizeCore m_core;
  std::unique_ptr<CGameClient> m_client;
};
} // namespace KODI::GAME

TEST_F(TestGameClientSerializeSize, FixedSizeClientIsAskedOnce)
{
  SetSerializationQuirks(GAME_SERIALIZATION_QUIRK_INCOMPLETE |
                         GAME_SERIALIZATION_QUIRK_FRONT_VARIABLE_SIZE);
  StartPlaying();
  m_core.size = 100;
  EXPECT_EQ(m_client->GetSerializeSize(), 100u);

  m_core.size = 200;
  EXPECT_EQ(m_client->GetSerializeSize(CGameClient::SerializeSizeMode::Fresh), 100u);
  EXPECT_EQ(m_client->GetSerializeSize(CGameClient::SerializeSizeMode::Fresh), 100u);
  EXPECT_EQ(m_core.sizeCalls, 1u);
}

TEST_F(TestGameClientSerializeSize, VariableSizeClientIsAskedForEachSavestate)
{
  SetSerializationQuirks(GAME_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE);
  StartPlaying();
  m_core.size = 100;
  EXPECT_EQ(m_client->GetSerializeSize(), 100u);

  m_core.size = 200;
  EXPECT_EQ(m_client->GetSerializeSize(CGameClient::SerializeSizeMode::Fresh), 200u);
  m_core.size = 150;
  EXPECT_EQ(m_client->GetSerializeSize(CGameClient::SerializeSizeMode::Fresh), 150u);
  EXPECT_EQ(m_core.sizeCalls, 3u);

  // Rewind and run-ahead keep the first size
  EXPECT_EQ(m_client->GetSerializeSize(), 100u);
  EXPECT_EQ(m_core.sizeCalls, 3u);
}

TEST_F(TestGameClientSerializeSize, VariableSizeSetBeforeGameplayIsKept)
{
  // Clients tell Kodi while the instance is created or the game is loaded
  SetSerializationQuirks(GAME_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE);
  ASSERT_TRUE(InitializeGameplay());
  TestMember<ClientFrameRun>(*m_client) = true;

  m_core.size = 100;
  EXPECT_EQ(m_client->GetSerializeSize(CGameClient::SerializeSizeMode::Fresh), 100u);
  m_core.size = 200;
  EXPECT_EQ(m_client->GetSerializeSize(CGameClient::SerializeSizeMode::Fresh), 200u);
}
