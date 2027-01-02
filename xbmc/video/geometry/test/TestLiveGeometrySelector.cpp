/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/AspectRatioVocabulary.h"
#include "video/geometry/LiveGeometrySelector.h"

#include <optional>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::GEOMETRY;

namespace
{

constexpr int WIDTH = 3840;
constexpr int HEIGHT = 2160;
const CRectInt CODED{0, 0, WIDTH, HEIGHT};

// The rectangles the vocabulary's entries occupy in this frame. What is served is always one
// of these, never a reading itself.
const CRectInt SCOPE{0, 280, WIDTH, HEIGHT - 280}; //!< 3840x1600, exactly 2.40
const CRectInt CINEMASCOPE{0, 263, WIDTH, HEIGHT - 263}; //!< 3840x1634, 2.35
const CRectInt PILLAR{480, 0, WIDTH - 480, HEIGHT}; //!< 2880x2160, exactly 4:3

// What a frame of the scope body actually reads as - a line out from the entry's rectangle.
const CRectInt SCOPE_READ{0, 280, WIDTH, HEIGHT - 279};

// 2640x2160 is 1.22, which is within tolerance of no entry at all.
const CRectInt IMPLAUSIBLE{600, 0, WIDTH - 600, HEIGHT};

//! \brief A scope room, so a reading between 2.35 and 2.40 resolves the way the scan's would.
constexpr float AT_REST = 2.40f;

DetectionResult Reading(const CRectInt& rect)
{
  DetectionResult result;
  result.rect = rect;
  result.confidence = 0.8f;
  return result;
}

//! \brief A reading the detector produced but has no confidence in - a title card is text on
//! black, and its bounding box is whatever shape the words happen to make.
DetectionResult Unconfident(const CRectInt& rect)
{
  DetectionResult result;
  result.rect = rect;
  result.confidence = 0.0f;
  return result;
}

DetectionResult Dark()
{
  DetectionResult result;
  result.rect = CODED;
  result.degenerate = true;
  return result;
}

class TestLiveGeometrySelector : public ::testing::Test
{
protected:
  TestLiveGeometrySelector()
  {
    // These tests exercise the narrowing guard at three frames rather than its default.
    m_selector.SetParams({8, 3});
    m_selector.Configure(CODED, 1.0f, AT_REST);
  }

  //! \brief Feed \p rect once, expecting nothing to change.
  void Quiet(const CRectInt& rect)
  {
    EXPECT_FALSE(m_selector.Feed(Reading(rect)).has_value()) << "unexpected change";
  }

  //! \brief Feed \p rect once, expecting it to be served.
  LiveGeometryReading Served(const CRectInt& rect)
  {
    const auto out = m_selector.Feed(Reading(rect));
    EXPECT_TRUE(out.has_value()) << "expected a change to serve";
    return out.value_or(LiveGeometryReading{});
  }

  CLiveGeometrySelector m_selector;
};

TEST_F(TestLiveGeometrySelector, FirstReadingOfAStreamIsServedAtOnce)
{
  // Nothing is established, so there is nothing to weigh the opening frame against.
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, EveryRatioServedIsRemembered)
{
  // What a playback learned that the stored record does not have.
  Served(SCOPE_READ);
  Served(CODED);
  Quiet(PILLAR);
  Quiet(PILLAR);
  Served(PILLAR);

  ASSERT_EQ(3u, m_selector.Shapes().size());
  EXPECT_EQ(SCOPE, m_selector.Shapes()[0]);
  EXPECT_EQ(CODED, m_selector.Shapes()[1]);
  EXPECT_EQ(PILLAR, m_selector.Shapes()[2]);
}

TEST_F(TestLiveGeometrySelector, CutToAWiderRatioIsServedOnTheNextFrame)
{
  Served(SCOPE_READ);
  EXPECT_EQ(CODED, Served(CODED).rect);
}

TEST_F(TestLiveGeometrySelector, CutToANarrowerRatioIsServedAfterTheFrameGuard)
{
  Served(CODED);

  // Two frames of a shot that is dark top and bottom must not crop the picture...
  Quiet(SCOPE_READ);
  Quiet(SCOPE_READ);
  // ...the third says it is really a scope section.
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, ByDefaultANarrowerRatioIsServedOnTheFifthFrame)
{
  m_selector.SetParams({});
  Served(CODED);
  for (int i = 0; i < 4; ++i)
    Quiet(SCOPE_READ);
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, WithAGuardOfOneANarrowerRatioIsServedOnTheNextFrame)
{
  m_selector.SetParams({8, 1});
  Served(CODED);
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, AReadingWanderingBetweenNeighbouringRatiosStillNarrows)
{
  m_selector.SetParams({});

  // 1600 lines read as 2.40, 1602 and 1634 lines as 2.35.
  for (const CRectInt& other : {CRectInt{0, 280, WIDTH, 1882}, CRectInt{0, 263, WIDTH, 1897}})
  {
    m_selector.Configure(CODED, 1.0f, 16.0f / 9.0f);
    Served(CODED);
    for (int i = 0; i < 4; ++i)
      Quiet(i % 2 == 0 ? SCOPE_READ : other);
    EXPECT_EQ(CINEMASCOPE, Served(SCOPE_READ).rect);
  }
}

TEST_F(TestLiveGeometrySelector, RatiosThatAreNoNeighboursAreCountedApart)
{
  m_selector.SetParams({});
  Served(CODED);

  // 2.40 and 1.85.
  for (int i = 0; i < 20; ++i)
    Quiet(i % 2 == 0 ? SCOPE_READ : CRectInt{0, 42, WIDTH, HEIGHT - 42});
}

TEST_F(TestLiveGeometrySelector, OfTwoNeighbouringPillarboxesTheWiderIsServed)
{
  m_selector.SetParams({});
  Served(CODED);

  // 1.37 once, then 4:3.
  const CRectInt academy{440, 0, WIDTH - 440, HEIGHT};
  Quiet(academy);
  for (int i = 0; i < 3; ++i)
    Quiet(PILLAR);
  EXPECT_EQ(academy, Served(PILLAR).rect);
}

//! From a pillarbox to a letterbox the picture gets wider, although it also gets lower.
TEST_F(TestLiveGeometrySelector, APictureThatGainsOnOneAxisIsServedAtOnce)
{
  m_selector.SetParams({});
  Served(PILLAR);
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

//! What is served can lie inside the picture by the matching tolerance. A dark frame reaching
//! that far out on one axis and not on the other is no wider picture.
TEST_F(TestLiveGeometrySelector, ADarkFrameReachingThePictureBehindTheServedShapeIsCounted)
{
  struct Case
  {
    CRectInt frame;
    float atRest;
    CRectInt served;
    CRectInt dark;
  };
  const Case cases[] = {
      // 2.35 served as 2.40, dark at the sides.
      {{0, 0, 3840, 1632}, 2.40f, {0, 16, 3840, 1616}, {125, 0, 3715, 1632}},
      // 1.86 served as 1.85, dark at top and bottom.
      {{0, 0, 3840, 2064}, 1.78f, {11, 0, 3829, 2064}, {0, 22, 3840, 2042}},
      // The thinnest bars the detector reports.
      {{0, 0, 3840, 1632}, 2.40f, {0, 16, 3840, 1616}, {8, 0, 3832, 1632}},
      {{0, 0, 3840, 2064}, 2.40f, {11, 0, 3829, 2064}, {0, 8, 3840, 2056}},
  };

  for (const Case& c : cases)
  {
    SCOPED_TRACE(::testing::Message() << c.frame.Width() << "x" << c.frame.Height());
    m_selector.SetParams({});
    m_selector.Configure(c.frame, 1.0f, c.atRest);
    EXPECT_EQ(c.served, Served(c.frame).rect);
    for (int i = 0; i < 4; ++i)
      Quiet(c.dark);
    Quiet(c.frame);

    // Counted, so it is followed once it lasts.
    for (int i = 0; i < 4; ++i)
      Quiet(c.dark);
    Served(c.dark);
  }
}

//! A snapped shape can gain a lot where the reading gains only what lies behind the served shape.
TEST_F(TestLiveGeometrySelector, AReadingThatGainsLittleAndLosesElsewhereHasToLast)
{
  m_selector.SetParams({});
  EXPECT_EQ(SCOPE, Served({0, 264, WIDTH, HEIGHT - 264}).rect);

  // The same rows with dark sides read as 1.78, which would be the whole frame.
  Quiet({470, 264, WIDTH - 470, HEIGHT - 264});
  Quiet({0, 264, WIDTH, HEIGHT - 264});

  // A picture that really got a little higher, with a dark column at each side.
  const CRectInt higher{9, 263, WIDTH - 9, HEIGHT - 263};
  for (int i = 0; i < 4; ++i)
    Quiet(higher);
  EXPECT_EQ(CINEMASCOPE, Served(higher).rect);
}

TEST_F(TestLiveGeometrySelector, AReadingThatLosesElsewhereIsWiderBeyondToleranceAndJitter)
{
  m_selector.SetParams({});

  // 1600 lines are served, so 1640 are within the tolerance of 2% and the jitter of 8.
  EXPECT_EQ(SCOPE, Served(SCOPE).rect);
  Quiet({125, 260, WIDTH - 125, HEIGHT - 260});
  Served({125, 258, WIDTH - 125, HEIGHT - 258});
}

TEST_F(TestLiveGeometrySelector, AGainToANeighbouringRatioHasToLast)
{
  m_selector.SetParams({});
  EXPECT_EQ(SCOPE, Served(SCOPE).rect);
  for (int i = 0; i < 4; ++i)
    Quiet(CINEMASCOPE);
  EXPECT_EQ(CINEMASCOPE, Served(CINEMASCOPE).rect);
}

//! 817 lines are 2.35 and 816 are 2.40 in a scope room, so a 2.35 film reads as both.
TEST_F(TestLiveGeometrySelector, APictureReadingAsEitherNeighbourIsServedAsTheWider)
{
  const CRectInt frame{0, 0, 1920, 1080};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, AT_REST);
  Served({0, 132, 1920, 948});

  for (int i = 0; i < 4; ++i)
  {
    Quiet({0, 131, 1920, 948});
    Quiet({0, 132, 1920, 948});
  }
  EXPECT_EQ((CRectInt{0, 131, 1920, 949}), Served({0, 131, 1920, 948}).rect);
}

/*!
 * Measured on a 1.85 film broadcast in a 1080 line frame: the bars are 21 lines, and a reading
 * now and then came without them. Each one was served as 1.78 for a second or more.
 */
TEST_F(TestLiveGeometrySelector, AThinBarMissingFromSingleReadingsDoesNotWiden)
{
  const CRectInt frame{0, 0, 1920, 1080};
  const CRectInt flat{0, 21, 1920, 1059};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, AT_REST);
  EXPECT_EQ(flat, Served(flat).rect);

  for (int i = 0; i < 20; ++i)
  {
    SCOPED_TRACE(i);

    // Both bars missing, then only the top one.
    Quiet(i % 2 == 0 ? frame : CRectInt{0, 0, 1920, 1059});
    for (int j = 0; j < 2; ++j)
      Quiet(flat);
  }

  for (int i = 0; i < 5; ++i)
    Quiet(flat);

  // The bars really went.
  for (int i = 0; i < 4; ++i)
    Quiet(frame);
  EXPECT_EQ(frame, Served(frame).rect);
}

TEST_F(TestLiveGeometrySelector, ADarkFrameDoesNotStartAGainToANeighbouringRatioOver)
{
  const CRectInt frame{0, 0, 1920, 1080};
  const CRectInt flat{0, 21, 1920, 1059};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, AT_REST);
  Served(flat);

  // The picture is the whole frame now, and every third frame of it reads as scope.
  for (int i = 0; i < 2; ++i)
  {
    Quiet(frame);
    Quiet(frame);
    Quiet({0, 140, 1920, 940});
  }
  EXPECT_EQ(frame, Served(frame).rect);
}

TEST_F(TestLiveGeometrySelector, AGainBeingCountedDoesNotHoldUpANarrowerPicture)
{
  const CRectInt frame{0, 0, 1920, 1080};
  const CRectInt flat{0, 21, 1920, 1059};
  const CRectInt scope{0, 140, 1920, 940};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, AT_REST);
  Served(flat);

  Quiet(frame);
  for (int i = 0; i < 4; ++i)
    Quiet(scope);
  EXPECT_EQ(scope, Served(scope).rect);
}

TEST_F(TestLiveGeometrySelector, ADarkColumnDoesNotTakeAReadingOutOfTheGainItResolvesTo)
{
  const CRectInt frame{0, 0, 1920, 1080};
  const CRectInt wider{0, 131, 1920, 948};
  const CRectInt column{9, 131, 1920, 948};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, AT_REST);
  Served({0, 140, 1920, 940});

  Quiet(wider);
  Quiet(column);
  Quiet(column);
  Quiet(wider);
  EXPECT_EQ((CRectInt{0, 131, 1920, 949}), Served(column).rect);
}

TEST_F(TestLiveGeometrySelector, DarkColumnsBeforeTheFirstCleanFrameCountForTheGain)
{
  const CRectInt frame{0, 0, 1920, 1080};
  const CRectInt column{9, 131, 1920, 948};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, AT_REST);
  Served({0, 140, 1920, 940});

  for (int i = 0; i < 4; ++i)
    Quiet(column);
  EXPECT_EQ((CRectInt{0, 131, 1920, 949}), Served({0, 131, 1920, 948}).rect);
}

TEST_F(TestLiveGeometrySelector, AGainFromUnivisiumToItsNeighbourHasToLast)
{
  const CRectInt frame{0, 0, 1920, 1080};
  const CRectInt univisium{0, 60, 1920, 1020};
  const CRectInt topBarMissing{0, 0, 1920, 1020};

  m_selector.SetParams({});
  m_selector.Configure(frame, 1.0f, 2.40f);
  Served(univisium);

  Quiet(topBarMissing);
  for (int i = 0; i < 5; ++i)
    Quiet(univisium);

  for (int i = 0; i < 4; ++i)
    Quiet(topBarMissing);
  EXPECT_EQ((CRectInt{0, 35, 1920, 1045}), Served(topBarMissing).rect);
}

//! Dark rows pass for bars, so a dark frame reads narrower than the picture is.
TEST_F(TestLiveGeometrySelector, ADarkFrameAmongThoseCountedDoesNotNarrowWhatIsServed)
{
  m_selector.SetParams({});

  for (int dark = 0; dark < 5; ++dark)
  {
    SCOPED_TRACE(dark);
    m_selector.Configure(CODED, 1.0f, AT_REST);
    Served(CODED);
    for (int i = 0; i < 4; ++i)
      Quiet(i == dark ? SCOPE_READ : CINEMASCOPE);
    EXPECT_EQ(CINEMASCOPE, Served(dark == 4 ? SCOPE_READ : CINEMASCOPE).rect);
    Quiet(CINEMASCOPE);
  }
}

TEST_F(TestLiveGeometrySelector, ASingleOddFrameNeverMovesTheShape)
{
  Served(CODED);
  Quiet(SCOPE_READ);
  Quiet(CODED); // back to what is served: the run is abandoned
  Quiet(SCOPE_READ);
  Quiet(SCOPE_READ);
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, SeekServesWhereItLandedRatherThanWhereItLeft)
{
  Served(SCOPE_READ);
  m_selector.ResetForSeek();
  EXPECT_EQ(CODED, Served(CODED).rect);
}

TEST_F(TestLiveGeometrySelector, SeekIntoTheSameRatioServesNothing)
{
  Served(SCOPE_READ);
  m_selector.ResetForSeek();
  Quiet(SCOPE_READ);
}

TEST_F(TestLiveGeometrySelector, SeekIntoANarrowerRatioSkipsTheFrameGuard)
{
  Served(CODED);
  m_selector.ResetForSeek();
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, AWanderingBoundaryPublishesOnce)
{
  // Readings taken frame by frame from a dark scope passage at 4K. Each differs from the last
  // by more than the scan's eight-pixel tolerance, so matching on the rectangle published eight
  // shapes in half a second and stalled video output. They are all 2.40, and resolving to the
  // ratio rather than to the reading is what collapses them.
  const int wander[][2] = {{282, 1582}, {288, 1588}, {288, 1578}, {282, 1595},
                           {288, 1576}, {288, 1589}, {288, 1569}, {284, 1596}};

  Served(SCOPE_READ);
  for (const auto& reading : wander)
  {
    const CRectInt rect{0, reading[0], WIDTH, reading[0] + reading[1]};
    EXPECT_FALSE(m_selector.Feed(Reading(rect)).has_value())
        << "wander at y" << reading[0] << " height " << reading[1] << " published a change";
  }

  EXPECT_EQ(1u, m_selector.Shapes().size()) << "one ratio was seen, not nine";
}

/*!
 * Measured on a scope film's archive-footage finale (Disclosure Day, 2026-08-20): the disc
 * letterboxes its own inserts, so a 16:9 archive clip reads as 2828x1608 at 506,276 - a 16:9
 * shape composed entirely inside the scope band. Resolving that to the vocabulary and fitting
 * the ratio to the frame claimed the full 3840x2160, and the picture spent twenty seconds
 * shrunk into a 16:9 window. The reading never touched a row outside the band; a rectangle
 * that gains ground the reading itself never reached is not evidence of a wider picture.
 */
TEST_F(TestLiveGeometrySelector, AnInsertComposedInsideTheServedShapeIsNotAWiderPicture)
{
  const CRectInt SIXTEEN_NINE_INSERT{506, 276, 506 + 2828, 276 + 1608};

  Served(SCOPE_READ);
  for (int i = 0; i < 10; ++i)
    Quiet(SIXTEEN_NINE_INSERT);

  EXPECT_EQ(SCOPE, *m_selector.Published());
  EXPECT_EQ(1u, m_selector.Shapes().size());
}

TEST_F(TestLiveGeometrySelector, AReadingBeyondTheServedShapeStillWidensAtOnce)
{
  // A real cut to 1.90 uses rows the scope band does not have, and that is the difference
  // between it and an insert: the reading itself reaches outside what is served.
  Served(SCOPE_READ);
  EXPECT_EQ((CRectInt{0, 69, WIDTH, 2091}), Served(CRectInt{0, 69, WIDTH, HEIGHT - 69}).rect);
}

TEST_F(TestLiveGeometrySelector, AnInsertNarrowerThanItsRatioClaimsIsStillComposition)
{
  // A 4:3-shaped insert inside the scope band resolves to the pillarbox entry, which is
  // narrower on one axis and taller on the other. The tall half is still ground the reading
  // never touched, so it is composition, not a section - the mixed direction must not fall
  // through to the narrowing guard and be served after three frames.
  const CRectInt FOUR_THREE_INSERT{848, 276, 848 + 2144, 276 + 1608};

  Served(SCOPE_READ);
  for (int i = 0; i < 10; ++i)
    Quiet(FOUR_THREE_INSERT);

  EXPECT_EQ(SCOPE, *m_selector.Published());
  EXPECT_EQ(1u, m_selector.Shapes().size());
}

TEST_F(TestLiveGeometrySelector, SeekIntoAnInsertKeepsTheServedShape)
{
  // Landing mid-insert after a jump: the reading is authoritative about where playback
  // landed, but it still lies inside what is served, so what is served still covers it.
  const CRectInt SIXTEEN_NINE_INSERT{506, 276, 506 + 2828, 276 + 1608};

  Served(SCOPE_READ);
  m_selector.ResetForSeek();
  Quiet(SIXTEEN_NINE_INSERT);
  EXPECT_EQ(SCOPE, *m_selector.Published());
}

TEST_F(TestLiveGeometrySelector, AShapeCorrespondingToNoRealRatioIsRefused)
{
  // Still a detector failure rather than a discovery: the vocabulary is what separates the two.
  Served(CODED);
  for (int i = 0; i < 10; ++i)
    Quiet(IMPLAUSIBLE);

  EXPECT_EQ(1u, m_selector.Shapes().size());
}

TEST_F(TestLiveGeometrySelector, AnAnalogueRecordingNarrowedByItsBlankingIsServedAs4x3)
{
  // 2772x2160 is 1.28.
  EXPECT_EQ(PILLAR, Served({534, 0, WIDTH - 534, HEIGHT}).rect);

  // 2754 columns are as narrow as blanking makes it. With 2752 it is no 4:3 picture.
  m_selector.Configure(CODED, 1.0f, AT_REST);
  Quiet({544, 0, WIDTH - 544, HEIGHT});
  EXPECT_EQ(PILLAR, Served({543, 0, WIDTH - 543, HEIGHT}).rect);
}

TEST_F(TestLiveGeometrySelector, APictureThat4x3DoesNotHoldIsNotCutToIt)
{
  struct Case
  {
    CRectInt frame;
    CRectInt picture;
  };
  const Case cases[] = {
      // The blanking was cropped off when the file was encoded.
      {{0, 0, 1384, 1080}, {0, 0, 1384, 1080}},
      {{0, 0, 640, 496}, {0, 0, 640, 496}},
      // Off centre.
      {{0, 0, 1280, 1080}, {0, 0, 1200, 938}},
      {CODED, {0, 0, 2764, HEIGHT}},
      {CODED, {1076, 0, WIDTH, HEIGHT}},
  };

  for (const Case& c : cases)
  {
    SCOPED_TRACE(::testing::Message() << c.picture.Width() << "x" << c.picture.Height());
    m_selector.Configure(c.frame, 1.0f, AT_REST);
    Quiet(c.picture);
  }
}

TEST_F(TestLiveGeometrySelector, BlankingIsNotReadAs4x3WhenTheViewerExcludedIt)
{
  ASSERT_TRUE(KODI::UTILS::CAspectRatioVocabulary::Apply(
      R"(<aspectratios><ratio value="1.33" detect="false"/></aspectratios>)"));
  Quiet({534, 0, WIDTH - 534, HEIGHT});
  KODI::UTILS::CAspectRatioVocabulary::Reset();
}

/*!
 * Measured on a scope episode's opening: the detector read the bounding box of the credits
 * text, honestly, at zero confidence. One of those boxes resolved to a real ratio and was
 * served over the actual picture for the rest of the episode.
 */
TEST_F(TestLiveGeometrySelector, AReadingTheDetectorHasNoConfidenceInIsRefused)
{
  Served(SCOPE_READ);

  // 3840x1746 is 2.20, a ratio that exists - the vocabulary cannot tell this from a real one.
  for (int i = 0; i < 10; ++i)
    EXPECT_FALSE(m_selector.Feed(Unconfident(CRectInt{0, 207, WIDTH, HEIGHT - 207})).has_value());

  ASSERT_EQ(1u, m_selector.Shapes().size()) << "a shape with no evidence behind it was recorded";
  EXPECT_EQ(SCOPE, *m_selector.Published());
}

TEST_F(TestLiveGeometrySelector, AnUnconfidentReadingNeitherConfirmsNorInterruptsARun)
{
  Served(CODED);
  Quiet(SCOPE_READ);
  EXPECT_FALSE(m_selector.Feed(Unconfident(SCOPE_READ)).has_value());
  Quiet(SCOPE_READ);
  // It counted for nothing and cost nothing: the third confident frame still commits.
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

/*!
 * The gap between neighbouring ratios is smaller than a tolerance sized to absorb a wandering
 * boundary, which is why the comparison is against resolved rectangles and the floor stays
 * tight. 2.20 and 2.40 are seventy-three lines apart on this frame.
 */
TEST_F(TestLiveGeometrySelector, ANeighbouringRatioIsNotTheSameShape)
{
  const CRectInt TWENTY_TWO{0, 207, WIDTH, HEIGHT - 207};

  Served(TWENTY_TWO);
  Quiet(SCOPE_READ);
  Quiet(SCOPE_READ);
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect) << "2.40 could not replace 2.20";
}

/*!
 * Exactly at the floor is the same edge, not a different one - the comparison is <=. No pair of
 * neighbouring entries lands on the default eight, so the boundary is reached by moving the
 * floor onto a pair rather than by finding a pair that sits on it: 2.20 and 2.40 are
 * seventy-three lines apart here, so seventy-three merges them and seventy-two does not.
 */
TEST_F(TestLiveGeometrySelector, ARatioExactlyTheFloorAwayIsTheSameShape)
{
  const CRectInt TWENTY_TWO{0, 207, WIDTH, HEIGHT - 207};

  m_selector.SetParams({73, 1});
  Served(TWENTY_TWO);
  Quiet(SCOPE_READ);

  EXPECT_EQ(1u, m_selector.Shapes().size()) << "the two were not read as one shape";
}

TEST_F(TestLiveGeometrySelector, ARatioOneLineFurtherIsADifferentShape)
{
  const CRectInt TWENTY_TWO{0, 207, WIDTH, HEIGHT - 207};

  m_selector.SetParams({72, 1});
  Served(TWENTY_TWO);

  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
  EXPECT_EQ(2u, m_selector.Shapes().size());
}

TEST_F(TestLiveGeometrySelector, DarkFramesChangeNothingAndInterruptNothing)
{
  Served(CODED);
  Quiet(SCOPE_READ);
  EXPECT_FALSE(m_selector.Feed(Dark()).has_value());
  Quiet(SCOPE_READ);
  // The dark frame neither counted towards the guard nor reset it.
  EXPECT_EQ(SCOPE, Served(SCOPE_READ).rect);
}

TEST_F(TestLiveGeometrySelector, ReadingTheServedShapeAgainServesNothing)
{
  Served(SCOPE_READ);
  Quiet(SCOPE_READ);
  Quiet(SCOPE);
}

TEST_F(TestLiveGeometrySelector, VariesOnlyOnceASecondShapeHasBeenServed)
{
  EXPECT_FALSE(Served(SCOPE_READ).varies);
  EXPECT_TRUE(Served(CODED).varies);
}

TEST_F(TestLiveGeometrySelector, TheRatioIsJudgedInDisplaySpace)
{
  // A 720x576 DVD displayed at 16:9 is coded at 1.25, which matches no entry; with the pixel
  // aspect applied it is 1.78 and resolves. The rectangle served is in coded pixels, so the
  // entry's ratio has to come back through the pixel aspect to land on the whole frame.
  CLiveGeometrySelector dvd;
  const CRectInt frame{0, 0, 720, 576};
  dvd.Configure(frame, (16.0f / 9.0f) / (720.0f / 576.0f));

  const auto out = dvd.Feed(Reading(frame));
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(frame, out->rect);
}

TEST_F(TestLiveGeometrySelector, ConfiguringForAStreamForgetsEverything)
{
  Served(SCOPE_READ);
  m_selector.Configure(CODED, 1.0f, AT_REST);

  EXPECT_FALSE(m_selector.HasPublished());
  EXPECT_TRUE(m_selector.Shapes().empty());
  EXPECT_FALSE(Served(SCOPE_READ).varies);
}

TEST_F(TestLiveGeometrySelector, UnconfiguredFeedsNothing)
{
  CLiveGeometrySelector fresh;
  EXPECT_FALSE(fresh.Feed(Reading(SCOPE)).has_value());
  EXPECT_FALSE(fresh.Feed(Reading(CODED)).has_value());
}

// An ATSC subchannel sends a 4:3 frame holding a letterboxed picture, flagged 16:9.
const CRectInt SD_FRAME{0, 0, 704, 480};
constexpr float SD_WIDE_PAR = (16.0f / 9.0f) / (704.0f / 480.0f);
const CRectInt SD_LETTERBOX_READ{0, 54, 704, 430}; //!< 2.27 as flagged, 1.70 as 4:3

TEST_F(TestLiveGeometrySelector, PictureOfNoRatioInAMisflaggedSdFrameReadsItAsTheOtherShape)
{
  CLiveGeometrySelector sd;
  sd.Configure(SD_FRAME, SD_WIDE_PAR, 1.78f);

  const auto out = sd.Feed(Reading(SD_LETTERBOX_READ));
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ((CRectInt{0, 60, 704, 420}), out->rect);
  EXPECT_FLOAT_EQ(0.75f, out->frameCorrection);
}

TEST_F(TestLiveGeometrySelector, AnSdLetterboxReadingAsNeighbouringRatiosStillNarrows)
{
  struct Case
  {
    float par;
    CRectInt odd;
    CRectInt even;
    CRectInt served;
  };
  const Case cases[] = {
      // In a 4:3 frame, 356 and 352 of 480 lines read as 1.78 and 1.85.
      {(4.0f / 3.0f) / (704.0f / 480.0f), {0, 62, 704, 418}, {0, 64, 704, 416}, {0, 60, 704, 420}},
      // Flagged 16:9 and read as 4:3, 376 and 380 lines read as 1.78 and 1.66.
      {SD_WIDE_PAR, SD_LETTERBOX_READ, {0, 50, 704, 430}, {0, 47, 704, 433}},
  };

  for (const Case& c : cases)
  {
    SCOPED_TRACE(c.par);
    CLiveGeometrySelector sd;
    sd.Configure(SD_FRAME, c.par, 1.78f);
    ASSERT_TRUE(sd.Feed(Reading(SD_FRAME)).has_value());
    for (int i = 0; i < 4; ++i)
      EXPECT_FALSE(sd.Feed(Reading(i % 2 == 0 ? c.odd : c.even)).has_value());
    const auto out = sd.Feed(Reading(c.odd));
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(c.served, out->rect);
  }
}

TEST_F(TestLiveGeometrySelector, AnSdReadingInTheOtherShapeIsCountedApart)
{
  CLiveGeometrySelector sd;
  sd.Configure(SD_FRAME, SD_WIDE_PAR, 1.78f);
  ASSERT_TRUE(sd.Feed(Reading(SD_FRAME)).has_value());

  // 2.20 as flagged once, then 1.66 as 4:3.
  EXPECT_FALSE(sd.Feed(Reading({0, 46, 704, 434})).has_value());
  for (int i = 0; i < 4; ++i)
    EXPECT_FALSE(sd.Feed(Reading({0, 40, 704, 440})).has_value());
  const auto out = sd.Feed(Reading({0, 40, 704, 440}));
  ASSERT_TRUE(out.has_value());
  EXPECT_FLOAT_EQ(0.75f, out->frameCorrection);
  EXPECT_FALSE(sd.Feed(Reading({0, 40, 704, 440})).has_value());
}

TEST_F(TestLiveGeometrySelector, AnSdReadingInTheOtherShapeWithTheSameEdgesIsCounted)
{
  CLiveGeometrySelector sd;
  sd.Configure(SD_FRAME, SD_WIDE_PAR, 1.78f);
  const auto served = sd.Feed(Reading(SD_LETTERBOX_READ));
  ASSERT_TRUE(served.has_value());
  EXPECT_FLOAT_EQ(0.75f, served->frameCorrection);

  // 2.35 as flagged.
  for (int i = 0; i < 4; ++i)
    EXPECT_FALSE(sd.Feed(Reading({0, 57, 704, 427})).has_value());
  const auto out = sd.Feed(Reading({0, 57, 704, 427}));
  ASSERT_TRUE(out.has_value());
  EXPECT_FLOAT_EQ(1.0f, out->frameCorrection);
}

TEST_F(TestLiveGeometrySelector, AnSdFrameBackInItsFlaggedShapeIsServedAtOnce)
{
  CLiveGeometrySelector sd;
  sd.Configure(SD_FRAME, SD_WIDE_PAR, 1.78f);
  ASSERT_TRUE(sd.Feed(Reading(SD_LETTERBOX_READ)).has_value());

  const auto out = sd.Feed(Reading(SD_FRAME));
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(SD_FRAME, out->rect);
  EXPECT_FLOAT_EQ(1.0f, out->frameCorrection);
}

TEST_F(TestLiveGeometrySelector, SdPictureOfARealRatioKeepsTheFlag)
{
  CLiveGeometrySelector sd;
  sd.Configure(SD_FRAME, SD_WIDE_PAR, 1.78f);

  const auto out = sd.Feed(Reading(SD_FRAME));
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(SD_FRAME, out->rect);
  EXPECT_FLOAT_EQ(1.0f, out->frameCorrection);
}

TEST_F(TestLiveGeometrySelector, HdPictureOfNoRatioIsStillRefused)
{
  // 1920x846 is the same 2.27, but only an SD frame is read as the other shape.
  CLiveGeometrySelector hd;
  hd.Configure({0, 0, 1920, 1080}, 1.0f, 1.78f);

  EXPECT_FALSE(hd.Feed(Reading({0, 117, 1920, 963})).has_value());
  EXPECT_FALSE(hd.HasPublished());
}

TEST_F(TestLiveGeometrySelector, PixelRatioTheUserSetIsWhatAReadingIsJudgedThrough)
{
  // With the pixel ratio set to 0.78 the frame is no SD shape, so it is not read as the
  // other one; the picture is 1.77 through that ratio and resolves to 16:9.
  CLiveGeometrySelector sd;
  sd.Configure(SD_FRAME, SD_WIDE_PAR * 0.78f, 1.78f);

  const auto out = sd.Feed(Reading(SD_LETTERBOX_READ));
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ((CRectInt{0, 53, 704, 427}), out->rect);
  EXPECT_FLOAT_EQ(1.0f, out->frameCorrection);
}

} // namespace
