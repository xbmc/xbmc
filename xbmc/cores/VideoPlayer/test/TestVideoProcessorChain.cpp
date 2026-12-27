/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/VideoProcessorChain.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr double DURATION = 1e6 / 24.0;

// Gives each picture new textures, and accepts only those that the add-on before still keeps
class CAddon
{
public:
  CAddon(uintptr_t firstTexture, const CAddon* previous)
    : m_previous(previous),
      m_texture(firstTexture)
  {
    m_toAddon.addonInstance = this;
    m_toAddon.render =
        [](const AddonInstance_VideoProcessor* instance, const VIDEO_PROCESSOR_TEXTURES* current,
           const VIDEO_PROCESSOR_TEXTURES* next, double position, VIDEO_PROCESSOR_TEXTURES* output)
    {
      return static_cast<CAddon*>(instance->toAddon->addonInstance)
          ->Render(*current, next, position, *output);
    };
  }

  struct Call
  {
    uint64_t current;
    uint64_t next;
    double pts;
    double position;
  };

  AddonInstance_VideoProcessor instance{nullptr, &m_toAddon};
  bool accept{true};
  size_t keeps{2}; // the pictures until the second next call
  std::vector<Call> calls;

private:
  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              VIDEO_PROCESSOR_TEXTURES& output)
  {
    calls.push_back({current.id, next ? next->id : 0, current.pts, position});
    if (m_previous && m_previous->accept)
    {
      EXPECT_TRUE(m_previous->Keeps(current.planes[0]));
      EXPECT_TRUE(!next || m_previous->Keeps(next->planes[0]));
      EXPECT_FLOAT_EQ(1.0f, current.scale);
    }
    if (!accept)
      return false;
    output.planes[0] = output.planes[1] = ++m_texture;
    m_kept.push_back(m_texture);
    if (m_kept.size() > keeps)
      m_kept.erase(m_kept.begin());
    return true;
  }

  bool Keeps(uintptr_t texture) const { return std::ranges::count(m_kept, texture) == 1; }

  const CAddon* m_previous;
  uintptr_t m_texture;
  std::vector<uintptr_t> m_kept;
  KodiToAddonFuncTable_VideoProcessor m_toAddon{};
};

VIDEO_PROCESSOR_TEXTURES GetDecoded(uint64_t id)
{
  return {id, static_cast<double>(id) * DURATION, {id, id, 0}, 64.0f, 0, 0};
}
} // namespace

TEST(TestVideoProcessorChain, AddonBeforeRateChangeRendersDecodedPicturesOnce)
{
  CAddon first(1000, nullptr);
  CAddon interpolation(2000, &first);
  interpolation.keeps = 1;
  CAddon last(3000, &interpolation);

  const VIDEO_PROCESSOR_FORMAT film = {1920, 1080, VIDEO_PROCESSOR_STEREO_NONE, 24.0, {}};
  VIDEO_PROCESSOR_FORMAT smooth = film;
  smooth.fps = 48.0;
  CVideoProcessorChain chain(VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR);
  chain.Add(first.instance, film, film);
  chain.Add(interpolation.instance, film, smooth);
  chain.Add(last.instance, smooth, smooth);

  constexpr uint64_t COUNT = 5;
  for (uint64_t id = 1; id <= COUNT; ++id)
  {
    const VIDEO_PROCESSOR_TEXTURES current = GetDecoded(id);
    const VIDEO_PROCESSOR_TEXTURES next = GetDecoded(id + 1);
    for (const double position : {0.0, 0.5})
    {
      VIDEO_PROCESSOR_TEXTURES output = {};
      ASSERT_TRUE(chain.Render(current, &next, position, output));
      EXPECT_EQ(3000 + last.calls.size(), output.planes[0]);
      EXPECT_EQ(id, output.id);
      EXPECT_DOUBLE_EQ(current.pts + position * DURATION, output.pts);
      EXPECT_DOUBLE_EQ(output.pts, last.calls.back().pts);
      EXPECT_EQ(0u, last.calls.back().next);
      EXPECT_EQ(id + 1, interpolation.calls.back().next);
      EXPECT_DOUBLE_EQ(position, interpolation.calls.back().position);
    }
  }
  EXPECT_EQ(COUNT + 1, first.calls.size());
  EXPECT_EQ(2 * COUNT, interpolation.calls.size());
  EXPECT_EQ(2 * COUNT, last.calls.size());

  // A picture alone, as in trick play, was rendered as the next one before
  const VIDEO_PROCESSOR_TEXTURES alone = GetDecoded(COUNT + 1);
  VIDEO_PROCESSOR_TEXTURES output = {};
  EXPECT_TRUE(chain.Render(alone, nullptr, 0.0, output));
  EXPECT_EQ(COUNT + 1, first.calls.size());

  // Both have to be kept when only the older one of the kept pictures is needed again
  const VIDEO_PROCESSOR_TEXTURES older = GetDecoded(COUNT);
  const VIDEO_PROCESSOR_TEXTURES other = GetDecoded(COUNT + 2);
  EXPECT_TRUE(chain.Render(older, &other, 0.5, output));

  // The last add-on gets the picture that is due when the interpolation leaves it
  interpolation.accept = false;
  EXPECT_TRUE(chain.Render(older, &other, 0.0, output));
  EXPECT_DOUBLE_EQ(older.pts, last.calls.back().pts);
  EXPECT_TRUE(chain.Render(older, &other, 1.0, output));
  EXPECT_DOUBLE_EQ(other.pts, last.calls.back().pts);
}

TEST(TestVideoProcessorChain, PictureThatAnAddonLeavesGoesOn)
{
  CAddon first(1000, nullptr);
  CAddon last(2000, &first);
  const VIDEO_PROCESSOR_FORMAT source = {1920, 1080, VIDEO_PROCESSOR_STEREO_NONE, 0.0, {}};
  VIDEO_PROCESSOR_FORMAT mapped = source;
  mapped.color.transfer = INPUTSTREAM_COLORTRC_BT709;
  CVideoProcessorChain chain(VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR);
  chain.Add(first.instance, source, source);
  chain.Add(last.instance, source, mapped);

  VIDEO_PROCESSOR_TEXTURES output = {};
  first.accept = false;
  EXPECT_TRUE(chain.Render(GetDecoded(1), nullptr, 0.0, output));
  EXPECT_EQ(2001u, output.planes[0]);

  // The first output has the wrong color without the second add-on
  first.accept = true;
  last.accept = false;
  output = GetDecoded(2);
  EXPECT_FALSE(chain.Render(GetDecoded(2), nullptr, 0.0, output));
  EXPECT_EQ(2u, output.planes[0]);
}

TEST(TestVideoProcessorChain, DecodedPictureIsNotTakenForARenderedOne)
{
  CAddon first(1000, nullptr);
  CAddon interpolation(2000, nullptr);
  const VIDEO_PROCESSOR_FORMAT film = {1920, 1080, VIDEO_PROCESSOR_STEREO_NONE, 24.0, {}};
  VIDEO_PROCESSOR_FORMAT smooth = film;
  smooth.fps = 48.0;
  CVideoProcessorChain chain(VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR);
  chain.Add(first.instance, film, film);
  chain.Add(interpolation.instance, film, smooth);

  // Both leave the first picture, but the first add-on renders the second one
  const VIDEO_PROCESSOR_TEXTURES current = GetDecoded(1);
  const VIDEO_PROCESSOR_TEXTURES next = GetDecoded(2);
  VIDEO_PROCESSOR_TEXTURES output = {};
  first.accept = interpolation.accept = false;
  EXPECT_FALSE(chain.Render(GetDecoded(0), &current, 0.0, output));
  first.accept = true;
  EXPECT_FALSE(chain.Render(current, &next, 0.5, output));
  EXPECT_TRUE(chain.Render(current, &next, 1.0, output));
  EXPECT_EQ(1001u, output.planes[0]);
}
