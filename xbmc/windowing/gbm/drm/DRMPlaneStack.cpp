/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMPlaneStack.h"

#include <algorithm>
#include <functional>

using namespace KODI::WINDOWING::GBM;

namespace
{

void MovePlane(PlaneLevels& levels, const PlaneZpos& plane, uint64_t level)
{
  if (plane.level != level)
    levels[plane.id] = level;
}

std::optional<PlaneRoles> StackRoles(const PlaneAbilities& video,
                                     const PlaneAbilities* page,
                                     const PlaneAbilities& gui)
{
  if (!gui.gui || &gui == &video)
    return {};
  if (page && (!page->page || page == &video || page == &gui))
    return {};

  const auto levels = page ? StackPlaneLevels(video.zpos, page->zpos, gui.zpos)
                           : StackPlaneLevels(video.zpos, gui.zpos);
  if (!levels)
    return {};

  return PlaneRoles{gui.zpos.id, video.zpos.id, page ? page->zpos.id : 0, *levels};
}

std::optional<PlaneRoles> RolesAbove(const PlaneAbilities& video,
                                     const std::vector<PlaneAbilities>& planes,
                                     bool withPage)
{
  for (const PlaneAbilities& gui : planes)
  {
    for (const PlaneAbilities& page : planes)
    {
      const auto roles = StackRoles(video, withPage ? &page : nullptr, gui);
      if (roles)
        return roles;
    }
  }

  return {};
}

} // unnamed namespace

PlaneRoles KODI::WINDOWING::GBM::ChoosePlaneRoles(const std::vector<PlaneAbilities>& planes,
                                                  bool directOutput)
{
  std::vector<const PlaneAbilities*> videos;
  for (const PlaneAbilities& plane : planes)
  {
    if (directOutput && plane.yuvFormats > 0)
      videos.push_back(&plane);
  }
  std::ranges::stable_sort(videos, std::ranges::greater(), &PlaneAbilities::yuvFormats);

  for (const bool withPage : {true, false})
  {
    for (const PlaneAbilities* video : videos)
    {
      const auto roles = RolesAbove(*video, planes, withPage);
      if (roles)
        return *roles;
    }
  }

  const auto gui = std::ranges::find(planes, true, &PlaneAbilities::gui);
  return PlaneRoles{gui != planes.end() ? gui->zpos.id : 0, 0, 0, {}};
}

std::optional<PlaneLevels> KODI::WINDOWING::GBM::StackPlaneLevels(const PlaneZpos& bottom,
                                                                  const PlaneZpos& top)
{
  PlaneLevels levels;

  if (top.level > bottom.level)
    return levels;

  if (!(top.available && bottom.available) && top.id > bottom.id)
    return levels;

  if (!bottom.immutable && top.immutable && top.level > bottom.min)
  {
    MovePlane(levels, bottom, bottom.min);
    return levels;
  }

  if (bottom.immutable && !top.immutable && top.max > bottom.level)
  {
    MovePlane(levels, top, top.max);
    return levels;
  }

  if (!bottom.immutable && !top.immutable && top.max > bottom.min)
  {
    MovePlane(levels, top, top.max);
    MovePlane(levels, bottom, bottom.min);
    return levels;
  }

  return {};
}

std::optional<PlaneLevels> KODI::WINDOWING::GBM::StackPlaneLevels(const PlaneZpos& bottom,
                                                                  const PlaneZpos& middle,
                                                                  const PlaneZpos& top)
{
  const uint64_t low = bottom.immutable ? bottom.level : bottom.min;
  const uint64_t high = top.immutable ? top.level : top.max;
  const uint64_t mid = middle.immutable ? middle.level : std::max(middle.min, low + 1);
  if (mid <= low || mid >= high || (!middle.immutable && mid > middle.max))
    return {};

  PlaneLevels levels;
  MovePlane(levels, bottom, low);
  MovePlane(levels, middle, mid);
  MovePlane(levels, top, high);
  return levels;
}

PlaneLevels KODI::WINDOWING::GBM::MutablePlaneLevels(const std::vector<PlaneZpos>& planes)
{
  PlaneLevels levels;
  for (const auto& plane : planes)
    if (plane.available && !plane.immutable)
      levels[plane.id] = plane.level;
  return levels;
}
