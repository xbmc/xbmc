/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/gbm/drm/DRMPlaneStack.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::GBM;

namespace
{

constexpr uint32_t LOWER_ID = 31;
constexpr uint32_t MIDDLE_ID = 34;
constexpr uint32_t UPPER_ID = 37;

PlaneZpos Mutable(uint32_t id, uint64_t level, uint64_t min, uint64_t max)
{
  return {.id = id, .available = true, .immutable = false, .level = level, .min = min, .max = max};
}

PlaneZpos Immutable(uint32_t id, uint64_t level)
{
  PlaneZpos zpos = Mutable(id, level, level, level);
  zpos.immutable = true;
  return zpos;
}

PlaneZpos WithoutZpos(uint32_t id)
{
  return {.id = id};
}

// sun50i-h618 DE33, the GUI as ARGB8888: one VI and two UI planes on the crtc
std::vector<PlaneAbilities> Sun50iH618Planes()
{
  return {{Mutable(33, 2, 0, 2), true, true, 18},  {Mutable(39, 0, 0, 2), true, true, 0},
          {Mutable(43, 1, 0, 2), true, true, 0},   {Mutable(48, 0, 0, 2), false, false, 0},
          {Mutable(54, 1, 0, 2), false, false, 0}, {Mutable(60, 2, 0, 2), false, false, 0}};
}

// rk3568 VOP2, the GUI as ARGB8888 with an AFBC modifier, which only the cluster windows take
std::vector<PlaneAbilities> Rk3568AfbcPlanes()
{
  return {{Mutable(33, 0, 0, 5), false, true, 0},  {Mutable(39, 1, 0, 5), false, true, 0},
          {Mutable(45, 2, 0, 5), false, true, 11}, {Mutable(51, 3, 0, 5), false, true, 11},
          {Mutable(57, 4, 0, 5), true, false, 4},  {Mutable(63, 5, 0, 5), true, false, 4}};
}

// sun50i-h618 DE33, the GUI as ARGB2101010, which only the video plane takes
std::vector<PlaneAbilities> Sun50iH618TenBitPlanes()
{
  return {{Mutable(33, 2, 0, 2), true, true, 18},  {Mutable(39, 0, 0, 2), false, true, 0},
          {Mutable(43, 1, 0, 2), false, true, 0},  {Mutable(48, 0, 0, 2), false, false, 0},
          {Mutable(54, 1, 0, 2), false, false, 0}, {Mutable(60, 2, 0, 2), false, false, 0}};
}

// rk3568 VOP2, the GUI as XR30 with an AFBC modifier, which only the cluster windows take
std::vector<PlaneAbilities> Rk3568TenBitAfbcPlanes()
{
  return {{Mutable(33, 0, 0, 5), false, true, 0},  {Mutable(39, 1, 0, 5), false, true, 0},
          {Mutable(45, 2, 0, 5), false, true, 11}, {Mutable(51, 3, 0, 5), false, true, 11},
          {Mutable(57, 4, 0, 5), true, false, 4},  {Mutable(63, 5, 0, 5), true, false, 4}};
}

} // unnamed namespace

TEST(TestDRMPlaneStack, PairAlreadyStackedKeepsItsLevels)
{
  const auto levels = StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 2), Mutable(UPPER_ID, 1, 0, 2));

  ASSERT_TRUE(levels.has_value());
  EXPECT_TRUE(levels->empty());
}

TEST(TestDRMPlaneStack, PairOfMutablePlanesMovesToTheEndsOfTheirRanges)
{
  const auto levels = StackPlaneLevels(Mutable(LOWER_ID, 1, 0, 2), Mutable(UPPER_ID, 0, 0, 2));

  ASSERT_TRUE(levels.has_value());
  EXPECT_EQ(*levels, (PlaneLevels{{LOWER_ID, 0}, {UPPER_ID, 2}}));
}

TEST(TestDRMPlaneStack, PairLeavesOutThePlaneAlreadyAtItsEnd)
{
  const auto bottomStays = StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 2), Mutable(UPPER_ID, 0, 0, 2));
  ASSERT_TRUE(bottomStays.has_value());
  EXPECT_EQ(*bottomStays, (PlaneLevels{{UPPER_ID, 2}}));

  const auto topStays = StackPlaneLevels(Mutable(LOWER_ID, 2, 0, 2), Mutable(UPPER_ID, 2, 0, 2));
  ASSERT_TRUE(topStays.has_value());
  EXPECT_EQ(*topStays, (PlaneLevels{{LOWER_ID, 0}}));
}

TEST(TestDRMPlaneStack, PairMovesOnlyTheMutablePlane)
{
  const auto below = StackPlaneLevels(Mutable(LOWER_ID, 1, 0, 2), Immutable(UPPER_ID, 1));
  ASSERT_TRUE(below.has_value());
  EXPECT_EQ(*below, (PlaneLevels{{LOWER_ID, 0}}));

  const auto above = StackPlaneLevels(Immutable(LOWER_ID, 1), Mutable(UPPER_ID, 0, 0, 2));
  ASSERT_TRUE(above.has_value());
  EXPECT_EQ(*above, (PlaneLevels{{UPPER_ID, 2}}));
}

TEST(TestDRMPlaneStack, PairWithoutRoomCannotBeStacked)
{
  EXPECT_FALSE(StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 2), Immutable(UPPER_ID, 0)).has_value());
  EXPECT_FALSE(StackPlaneLevels(Immutable(LOWER_ID, 2), Mutable(UPPER_ID, 0, 0, 2)).has_value());
  EXPECT_FALSE(StackPlaneLevels(Immutable(LOWER_ID, 1), Immutable(UPPER_ID, 1)).has_value());
  EXPECT_FALSE(StackPlaneLevels(Immutable(UPPER_ID, 1), Immutable(LOWER_ID, 0)).has_value());
}

TEST(TestDRMPlaneStack, PairWithCollapsedRanges)
{
  const PlaneZpos low = Mutable(LOWER_ID, 0, 0, 0);
  const PlaneZpos high = Mutable(UPPER_ID, 1, 1, 1);

  const auto apart = StackPlaneLevels(low, high);
  ASSERT_TRUE(apart.has_value());
  EXPECT_TRUE(apart->empty());

  EXPECT_FALSE(StackPlaneLevels(high, low).has_value());
  EXPECT_FALSE(StackPlaneLevels(Mutable(LOWER_ID, 1, 1, 1), high).has_value());
}

TEST(TestDRMPlaneStack, PairWithoutZposStacksByPlaneId)
{
  const auto ordered = StackPlaneLevels(WithoutZpos(LOWER_ID), WithoutZpos(UPPER_ID));
  ASSERT_TRUE(ordered.has_value());
  EXPECT_TRUE(ordered->empty());

  EXPECT_FALSE(StackPlaneLevels(WithoutZpos(UPPER_ID), WithoutZpos(LOWER_ID)).has_value());
}

TEST(TestDRMPlaneStack, TripleTakesLowestMiddleAndHighestLevel)
{
  const auto levels = StackPlaneLevels(Mutable(LOWER_ID, 1, 0, 2), Mutable(MIDDLE_ID, 0, 0, 2),
                                       Mutable(UPPER_ID, 1, 0, 2));

  ASSERT_TRUE(levels.has_value());
  EXPECT_EQ(*levels, (PlaneLevels{{LOWER_ID, 0}, {MIDDLE_ID, 1}, {UPPER_ID, 2}}));
}

TEST(TestDRMPlaneStack, TripleLeavesOutThePlanesAlreadyInPlace)
{
  const auto stacked = StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 2), Mutable(MIDDLE_ID, 1, 0, 2),
                                        Mutable(UPPER_ID, 2, 0, 2));
  ASSERT_TRUE(stacked.has_value());
  EXPECT_TRUE(stacked->empty());

  const auto bottomStays = StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 2), Mutable(MIDDLE_ID, 0, 0, 2),
                                            Mutable(UPPER_ID, 0, 0, 2));
  ASSERT_TRUE(bottomStays.has_value());
  EXPECT_EQ(*bottomStays, (PlaneLevels{{MIDDLE_ID, 1}, {UPPER_ID, 2}}));
}

TEST(TestDRMPlaneStack, TripleStacksAroundFixedPlanes)
{
  const auto aboveFixed = StackPlaneLevels(Immutable(LOWER_ID, 1), Mutable(MIDDLE_ID, 0, 0, 3),
                                           Mutable(UPPER_ID, 0, 0, 3));
  ASSERT_TRUE(aboveFixed.has_value());
  EXPECT_EQ(*aboveFixed, (PlaneLevels{{MIDDLE_ID, 2}, {UPPER_ID, 3}}));

  const auto between =
      StackPlaneLevels(Immutable(LOWER_ID, 0), Mutable(MIDDLE_ID, 4, 0, 5), Immutable(UPPER_ID, 2));
  ASSERT_TRUE(between.has_value());
  EXPECT_EQ(*between, (PlaneLevels{{MIDDLE_ID, 1}}));

  const auto allFixed =
      StackPlaneLevels(Immutable(LOWER_ID, 0), Immutable(MIDDLE_ID, 1), Immutable(UPPER_ID, 2));
  ASSERT_TRUE(allFixed.has_value());
  EXPECT_TRUE(allFixed->empty());
}

TEST(TestDRMPlaneStack, TripleWithoutALevelInBetweenCannotBeStacked)
{
  EXPECT_FALSE(StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 1), Mutable(MIDDLE_ID, 0, 0, 1),
                                Mutable(UPPER_ID, 1, 0, 1))
                   .has_value());
  EXPECT_FALSE(StackPlaneLevels(Mutable(LOWER_ID, 0, 0, 2), Mutable(MIDDLE_ID, 3, 3, 4),
                                Mutable(UPPER_ID, 2, 0, 2))
                   .has_value());
  EXPECT_FALSE(StackPlaneLevels(Immutable(LOWER_ID, 2), Mutable(MIDDLE_ID, 0, 0, 2),
                                Mutable(UPPER_ID, 0, 0, 5))
                   .has_value());
  EXPECT_FALSE(
      StackPlaneLevels(Immutable(LOWER_ID, 0), Immutable(MIDDLE_ID, 0), Mutable(UPPER_ID, 0, 0, 2))
          .has_value());
  EXPECT_FALSE(
      StackPlaneLevels(WithoutZpos(LOWER_ID), WithoutZpos(MIDDLE_ID), WithoutZpos(UPPER_ID))
          .has_value());
}

TEST(TestDRMPlaneStack, MutableLevelsKeepTheMutablePlanes)
{
  const std::vector<PlaneZpos> planes = {Mutable(LOWER_ID, 0, 0, 2), Mutable(UPPER_ID, 2, 0, 2)};

  EXPECT_EQ(MutablePlaneLevels(planes), (PlaneLevels{{LOWER_ID, 0}, {UPPER_ID, 2}}));
}

TEST(TestDRMPlaneStack, MutableLevelsLeaveOutTheImmutablePlanesAndThePlanesWithoutZpos)
{
  const std::vector<PlaneZpos> planes = {Immutable(LOWER_ID, 0), Mutable(MIDDLE_ID, 1, 0, 2),
                                         WithoutZpos(UPPER_ID)};

  EXPECT_EQ(MutablePlaneLevels(planes), (PlaneLevels{{MIDDLE_ID, 1}}));
}

TEST(TestDRMPlaneStack, MutableLevelsOfNoPlanes)
{
  EXPECT_TRUE(MutablePlaneLevels({}).empty());
}

TEST(TestDRMPlaneStack, RolesOfADisplayEngineWithOneVideoPlane)
{
  EXPECT_EQ(ChoosePlaneRoles(Sun50iH618Planes(), true),
            (PlaneRoles{39, 33, 43, {{33, 0}, {39, 2}}}));
}

TEST(TestDRMPlaneStack, RolesFollowTheModifierOfTheGui)
{
  EXPECT_EQ(ChoosePlaneRoles(Rk3568AfbcPlanes(), true),
            (PlaneRoles{57, 45, 33, {{33, 1}, {45, 0}, {57, 5}}}));
}

TEST(TestDRMPlaneStack, RolesLeaveTheOnlyGuiPlaneToTheGui)
{
  const std::vector<PlaneAbilities> planes = {{Mutable(LOWER_ID, 0, 0, 2), true, true, 9},
                                              {Mutable(MIDDLE_ID, 1, 0, 2), false, true, 0},
                                              {Mutable(UPPER_ID, 2, 0, 2), false, true, 4}};

  EXPECT_EQ(ChoosePlaneRoles(planes, true),
            (PlaneRoles{LOWER_ID, UPPER_ID, MIDDLE_ID, {{LOWER_ID, 2}, {UPPER_ID, 0}}}));
}

TEST(TestDRMPlaneStack, RolesOfFewerPlanes)
{
  const PlaneAbilities video{Mutable(LOWER_ID, 0, 0, 1), true, true, 9};
  const PlaneAbilities gui{Mutable(UPPER_ID, 1, 0, 1), true, true, 0};
  const PlaneAbilities fixed{Immutable(MIDDLE_ID, 1), false, true, 0};

  EXPECT_EQ(ChoosePlaneRoles({video, gui}, true), (PlaneRoles{UPPER_ID, LOWER_ID, 0, {}}));
  EXPECT_EQ(ChoosePlaneRoles({video, fixed, gui}, true), (PlaneRoles{UPPER_ID, LOWER_ID, 0, {}}));
  EXPECT_EQ(ChoosePlaneRoles({video}, true), (PlaneRoles{LOWER_ID, 0, 0, {}}));
  EXPECT_EQ(ChoosePlaneRoles({gui}, true), (PlaneRoles{UPPER_ID, 0, 0, {}}));
  EXPECT_EQ(ChoosePlaneRoles({fixed}, true), PlaneRoles());
}

TEST(TestDRMPlaneStack, RolesWithoutDirectOutputOfADisplayEngineWithOneVideoPlane)
{
  EXPECT_EQ(ChoosePlaneRoles(Sun50iH618Planes(), false), (PlaneRoles{33, 0, 0, {}}));
}

TEST(TestDRMPlaneStack, RolesWithoutDirectOutputFollowTheModifierOfTheGui)
{
  EXPECT_EQ(ChoosePlaneRoles(Rk3568AfbcPlanes(), false), (PlaneRoles{57, 0, 0, {}}));
}

TEST(TestDRMPlaneStack, RolesWithoutDirectOutputOfATenBitGui)
{
  EXPECT_EQ(ChoosePlaneRoles(Sun50iH618TenBitPlanes(), false), (PlaneRoles{33, 0, 0, {}}));
}

TEST(TestDRMPlaneStack, RolesWithoutDirectOutputOfATenBitGuiOnTheClusterWindows)
{
  EXPECT_EQ(ChoosePlaneRoles(Rk3568TenBitAfbcPlanes(), false), (PlaneRoles{57, 0, 0, {}}));
}

TEST(TestDRMPlaneStack, RolesWithoutDirectOutputOfFewerPlanes)
{
  const PlaneAbilities video{Mutable(LOWER_ID, 0, 0, 1), true, true, 9};
  const PlaneAbilities gui{Mutable(UPPER_ID, 1, 0, 1), true, true, 0};
  const PlaneAbilities fixed{Immutable(MIDDLE_ID, 1), false, true, 0};

  EXPECT_EQ(ChoosePlaneRoles({video, gui}, false), (PlaneRoles{LOWER_ID, 0, 0, {}}));
  EXPECT_EQ(ChoosePlaneRoles({fixed, gui, video}, false), (PlaneRoles{UPPER_ID, 0, 0, {}}));
  EXPECT_EQ(ChoosePlaneRoles({fixed}, false), PlaneRoles());
}

TEST(TestDRMPlaneStack, PlanesWithARoleAreStacked)
{
  constexpr uint32_t gui = 39;
  constexpr uint32_t video = 33;
  constexpr uint32_t overlay = 43;
  constexpr uint32_t other = 51;

  EXPECT_TRUE(IsStackedPlane(gui, gui, video, overlay));
  EXPECT_TRUE(IsStackedPlane(video, gui, video, overlay));
  EXPECT_TRUE(IsStackedPlane(overlay, gui, video, overlay));
  EXPECT_FALSE(IsStackedPlane(other, gui, video, overlay));

  EXPECT_FALSE(IsStackedPlane(overlay, gui, video, 0));
  EXPECT_TRUE(IsStackedPlane(video, 0, video, 0));
  EXPECT_FALSE(IsStackedPlane(gui, 0, video, 0));
  EXPECT_FALSE(IsStackedPlane(other, 0, 0, 0));
}
