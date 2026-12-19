/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <map>
#include <optional>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief The zpos property of a plane
 */
struct PlaneZpos
{
  uint32_t id{0};
  bool available{false};
  bool immutable{true};
  uint64_t level{0};
  uint64_t min{0};
  uint64_t max{0};
};

//! \brief zpos levels to set, by plane id
using PlaneLevels = std::map<uint32_t, uint64_t>;

/*!
 * \brief The levels that put one plane above another
 * \return the levels to set, none for a plane that keeps its level, or nullopt
 *         when the planes cannot be stacked that way
 */
std::optional<PlaneLevels> StackPlaneLevels(const PlaneZpos& bottom, const PlaneZpos& top);

/*!
 * \brief The levels that stack three planes: the lowest, a middle and the highest
 *        level of their ranges, around any plane whose level is fixed
 * \return the levels to set, none for a plane that keeps its level, or nullopt
 *         when the planes cannot be stacked that way
 */
std::optional<PlaneLevels> StackPlaneLevels(const PlaneZpos& bottom,
                                            const PlaneZpos& middle,
                                            const PlaneZpos& top);

/*!
 * \brief Whether a plane is one of the planes with a role, each given by its
 *        id or 0 for none
 */
constexpr bool IsStackedPlane(uint32_t plane, uint32_t gui, uint32_t video, uint32_t overlay)
{
  return plane != 0 && (plane == gui || plane == video || plane == overlay);
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
