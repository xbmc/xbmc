/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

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

//! \brief The level of every plane whose zpos is available and mutable, by plane id
PlaneLevels MutablePlaneLevels(const std::vector<PlaneZpos>& planes);

//! \brief What a plane can show on the crtc of the display
struct PlaneAbilities
{
  PlaneZpos zpos;
  bool gui{false}; //!< takes the framebuffers of the GUI
  bool page{false}; //!< takes the pictures of a page
  size_t yuvFormats{0}; //!< the number of video formats it takes
};

//! \brief The planes of a display by their role, each given by its id or 0 for none
struct PlaneRoles
{
  uint32_t gui{0};
  uint32_t video{0};
  uint32_t page{0};
  PlaneLevels levels; //!< what stacks the video, the page and the GUI plane in this order

  bool operator==(const PlaneRoles&) const = default;
};

/*!
 * \brief The roles of the planes of a display: with \p directOutput, the plane with the most
 *        video formats under a page plane and the GUI plane where three planes stack that way,
 *        under the GUI plane where two do, else the GUI plane alone. The first plane that fits
 *        takes each role.
 */
PlaneRoles ChoosePlaneRoles(const std::vector<PlaneAbilities>& planes, bool directOutput);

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
