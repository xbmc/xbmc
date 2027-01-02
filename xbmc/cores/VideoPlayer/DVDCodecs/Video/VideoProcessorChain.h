/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/video_processor.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

/*!
 * \brief Renders pictures with one add-on after the other.
 *
 * One of them can change the rate. Those before it render each decoded picture once, and it gets
 * two of these pictures. Those after it render each output picture.
 */
class CVideoProcessorChain
{
public:
  static bool IsSameColor(const VIDEO_PROCESSOR_COLOR& a, const VIDEO_PROCESSOR_COLOR& b)
  {
    return std::memcmp(&a, &b, sizeof(a)) == 0;
  }

  explicit CVideoProcessorChain(VIDEO_PROCESSOR_LAYOUT layout)
    : m_planes(layout == VIDEO_PROCESSOR_LAYOUT_PLANAR ? 3 : 2)
  {
  }

  void Add(const AddonInstance_VideoProcessor& instance,
           const VIDEO_PROCESSOR_FORMAT& input,
           const VIDEO_PROCESSOR_FORMAT& output)
  {
    const bool rate = input.fps != output.fps;
    m_rateChanged |= rate;
    m_stages.push_back({&instance, rate, !m_rateChanged,
                        input.width != output.width || input.height != output.height ||
                            input.stereo != output.stereo ||
                            !IsSameColor(input.color, output.color)});
  }

  /*!
   * \param output Not changed when there is none
   * \return false when the decoded picture has to be shown
   */
  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              VIDEO_PROCESSOR_TEXTURES& output)
  {
    VIDEO_PROCESSOR_TEXTURES pictures[2] = {current, next ? *next : VIDEO_PROCESSOR_TEXTURES{}};
    bool paired = next != nullptr;
    bool rendered[2] = {}; // whether an add-on made the planes
    for (Stage& stage : m_stages)
    {
      if (stage.decoded)
      {
        // The add-on keeps two pictures, which have to be these. The first one is rendered again if
        // the second one has replaced it.
        const VIDEO_PROCESSOR_TEXTURES inputs[2] = {pictures[0], pictures[1]};
        for (const int i : {0, 1, 0})
        {
          if (i == 1 && !paired)
            continue;
          const Latest& latest = GetLatest(stage, inputs[i]);
          if (!latest.rendered && stage.format)
            return false;
          pictures[i] = latest.rendered ? latest.picture : inputs[i];
          rendered[i] |= latest.rendered;
        }
        continue;
      }

      const bool done = Call(stage, pictures[0], stage.rate && paired ? &pictures[1] : nullptr,
                             stage.rate && paired ? position : 0.0, pictures[0]);
      if (!done && stage.format)
        return false;
      if (!done && stage.rate && paired && position >= 1.0)
      {
        pictures[0] = pictures[1];
        rendered[0] = rendered[1];
      }
      rendered[0] |= done;
      paired &= !stage.rate;
    }

    if (rendered[0])
      output = pictures[0];
    return rendered[0];
  }

  //! \brief Forget the pictures that the add-ons keep
  void Clear()
  {
    for (Stage& stage : m_stages)
      stage.latest = {};
  }

private:
  struct Latest
  {
    uint64_t id{0};
    bool rendered{false};
    VIDEO_PROCESSOR_TEXTURES picture{};
  };

  struct Stage
  {
    const AddonInstance_VideoProcessor* instance;
    bool rate; //!< changes the rate
    bool decoded; //!< renders decoded pictures, as nothing before it nor itself changes the rate
    bool format; //!< changes more than the content of the pictures
    std::array<Latest, 2> latest{}; //!< the newest one first
  };

  const Latest& GetLatest(Stage& stage, const VIDEO_PROCESSOR_TEXTURES& input) const
  {
    const auto it = std::ranges::find(stage.latest, input.id, &Latest::id);
    if (it != stage.latest.end())
      return *it;

    stage.latest[1] = stage.latest[0];
    Latest& latest = stage.latest[0];
    latest.id = input.id;
    latest.rendered = Call(stage, input, nullptr, 0.0, latest.picture);
    return latest;
  }

  bool Call(const Stage& stage,
            VIDEO_PROCESSOR_TEXTURES current,
            const VIDEO_PROCESSOR_TEXTURES* next,
            double position,
            VIDEO_PROCESSOR_TEXTURES& picture) const
  {
    VIDEO_PROCESSOR_TEXTURES result = current;
    std::ranges::fill(result.planes, 0);
    result.scale = 1.0f;
    if (next)
      result.pts += position * (next->pts - current.pts);

    VIDEO_PROCESSOR_TEXTURES output = result;
    if (!stage.instance->toAddon->render(stage.instance, &current, next, position, &output) ||
        std::find(output.planes, output.planes + m_planes, uintptr_t{0}) !=
            output.planes + m_planes)
      return false;

    // Only the planes are up to the add-on
    std::ranges::copy(output.planes, result.planes);
    picture = result;
    return true;
  }

  const int m_planes;
  bool m_rateChanged{false};
  std::vector<Stage> m_stages;
};
