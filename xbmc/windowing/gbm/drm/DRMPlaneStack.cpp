/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMPlaneStack.h"

#include <algorithm>

using namespace KODI::WINDOWING::GBM;

namespace
{

void MovePlane(PlaneLevels& levels, const PlaneZpos& plane, uint64_t level)
{
  if (plane.level != level)
    levels[plane.id] = level;
}

} // unnamed namespace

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
