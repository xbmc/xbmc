/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/kodi-dev-kit/include/kodi/addon-instance/VideoProcessor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoProcessorChain.h"

#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// A basic add-on, written as a real one: it doubles the rate when the display can show it, by
// giving the closest picture
class CBasicAddon : public kodi::addon::CInstanceVideoProcessor
{
public:
  using CInstanceVideoProcessor::CInstanceVideoProcessor;

  bool Open(const VIDEO_PROCESSOR_STREAM& stream, VIDEO_PROCESSOR_OUTPUT& output) override
  {
    if (stream.input.fps > 30.0)
      return false;
    output.format.fps = stream.input.fps * 2.0;
    return GetDisplayFps(output) == output.format.fps;
  }

  bool Submit(const VIDEO_PROCESSOR_PICTURE& picture) override
  {
    m_kept.push_back(picture.id);
    return true;
  }

  void Reset() override
  {
    for (const uint64_t id : m_kept)
      ReleasePicture(id);
    m_kept.clear();
  }

  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              VIDEO_PROCESSOR_TEXTURES& output) override
  {
    const VIDEO_PROCESSOR_TEXTURES& closest = next && position >= 0.5 ? *next : current;
    output.planes[0] = closest.planes[0];
    output.planes[1] = closest.planes[1];
    return true;
  }

private:
  std::vector<uint64_t> m_kept;
};

// What Kodi gives to an add-on, and how it calls it
class TestVideoProcessorAddon : public testing::Test
{
protected:
  TestVideoProcessorAddon()
  {
    m_toKodi.kodiInstance = this;
    m_toKodi.get_display_fps = [](KODI_HANDLE kodi, const VIDEO_PROCESSOR_OUTPUT*)
    { return static_cast<TestVideoProcessorAddon*>(kodi)->displayFps; };
    m_toKodi.release_picture = [](KODI_HANDLE kodi, uint64_t id)
    { static_cast<TestVideoProcessorAddon*>(kodi)->released.push_back(id); };
    m_struct.info = &m_info;
    m_struct.functions = &m_functions;
    m_struct.videoprocessor = &instance;
    addon = std::make_unique<CBasicAddon>(kodi::addon::IInstanceInfo(&m_struct));
    stream.input = stream.decoded = {1920, 1080, VIDEO_PROCESSOR_STEREO_NONE, 24.0, {}};
    output.format = stream.input;
  }

  double displayFps{48.0};
  std::vector<uint64_t> released;
  std::unique_ptr<CBasicAddon> addon;
  VIDEO_PROCESSOR_STREAM stream{};
  VIDEO_PROCESSOR_OUTPUT output{};

private:
  AddonToKodiFuncTable_VideoProcessor m_toKodi{};
  KodiToAddonFuncTable_VideoProcessor m_toAddon{};
  KODI_ADDON_INSTANCE_INFO m_info{};
  KODI_ADDON_INSTANCE_FUNC m_functions{};
  KODI_ADDON_INSTANCE_STRUCT m_struct{};

protected:
  AddonInstance_VideoProcessor instance{&m_toKodi, &m_toAddon};
};
} // namespace

TEST_F(TestVideoProcessorAddon, AcceptsWhatItCanProcess)
{
  EXPECT_TRUE(instance.toAddon->open(&instance, &stream, &output));
  EXPECT_DOUBLE_EQ(48.0, output.format.fps);

  displayFps = 60.0;
  EXPECT_FALSE(instance.toAddon->open(&instance, &stream, &output));

  stream.input.fps = 50.0;
  EXPECT_FALSE(instance.toAddon->open(&instance, &stream, &output));
}

TEST_F(TestVideoProcessorAddon, KeepsPicturesUntilItReleasesThem)
{
  const VIDEO_PROCESSOR_PACKET packet = {};
  EXPECT_TRUE(instance.toAddon->decode(&instance, &packet));
  for (const uint64_t id : {1, 2})
  {
    VIDEO_PROCESSOR_PICTURE picture = {};
    picture.id = id;
    EXPECT_TRUE(instance.toAddon->submit(&instance, &picture));
  }
  EXPECT_TRUE(released.empty());
  instance.toAddon->reset(&instance);
  EXPECT_EQ((std::vector<uint64_t>{1, 2}), released);
}

TEST_F(TestVideoProcessorAddon, RendersInAChain)
{
  ASSERT_TRUE(instance.toAddon->open(&instance, &stream, &output));
  CVideoProcessorChain chain(VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR);
  chain.Add(instance, stream.input, output.format);

  const VIDEO_PROCESSOR_TEXTURES current = {1, 0.0, {10, 11, 0}, 1.0f, 0, 0};
  const VIDEO_PROCESSOR_TEXTURES next = {2, 40000.0, {20, 21, 0}, 1.0f, 0, 0};
  VIDEO_PROCESSOR_TEXTURES shown = {};
  EXPECT_TRUE(chain.Render(current, &next, 0.0, shown));
  EXPECT_EQ(10u, shown.planes[0]);
  EXPECT_TRUE(chain.Render(current, &next, 0.5, shown));
  EXPECT_EQ(21u, shown.planes[1]);
  EXPECT_DOUBLE_EQ(20000.0, shown.pts);
  instance.toAddon->release_graphics(&instance);
}
