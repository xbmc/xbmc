/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/AspectRatioVocabulary.h"
#include "video/geometry/GeometryTransforms.h"
#include "video/geometry/test/GeometryTestHelpers.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::GEOMETRY;
using namespace KODI::VIDEO::GEOMETRY::TEST;
using namespace KODI::UTILS;

TEST(TestGeometryTransforms, SquarePixelsWhenNoDisplayAspectIsDeclared)
{
  StreamGeometry stream{CRectInt{0, 0, 1920, 1080}, 0.0f, 0};
  EXPECT_FLOAT_EQ(1.0f, PixelAspectRatio(stream));

  // Display space must degenerate to coded space rather than to nothing, so that content
  // with no anamorphic coding is unaffected by the correction existing at all.
  ExpectRect(ToSquarePixels(CRectInt{0, 140, 1920, 940}, stream), 0.0f, 140.0f, 1920.0f, 940.0f);
}

TEST(TestGeometryTransforms, AnamorphicPixelsAreWiderThanTheyAreCoded)
{
  EXPECT_NEAR(1.4222f, PixelAspectRatio(AnamorphicPal()), 0.0001f);
  ExpectRect(ToSquarePixels(CRectInt{0, 0, 720, 576}, AnamorphicPal()), 0.0f, 0.0f, 1024.0f,
             576.0f);
}

// The reason the resolver works in display space at all. A scope film on an anamorphic PAL
// DVD is coded at a ratio nothing was ever shot at - and that ratio is not merely meaningless,
// it is close enough to an unrelated entry to be accepted as it.
TEST(TestGeometryTransforms, CodedRatioOfAnamorphicScopeMatchesAnUnrelatedEntry)
{
  const CRectInt coded{0, 70, 720, 506};

  const float codedRatio = 720.0f / 436.0f;
  const auto asCoded = CAspectRatioVocabulary::Match(codedRatio, AspectRatioUse::Detect);
  ASSERT_TRUE(asCoded.has_value());
  EXPECT_FLOAT_EQ(1.66f, asCoded->ratio);

  const CRect upright = ToSquarePixels(coded, AnamorphicPal());
  const auto asDisplayed =
      CAspectRatioVocabulary::Match(upright.Width() / upright.Height(), AspectRatioUse::Detect);
  ASSERT_TRUE(asDisplayed.has_value());
  EXPECT_FLOAT_EQ(2.35f, asDisplayed->ratio);
}

TEST(TestGeometryTransforms, SquarePixelsAreExactWhenTheStreamAgreesWithItsCoding)
{
  // A stream declaring the ratio it is already coded at has square pixels, and must come back
  // out as the frame it went in as.
  const StreamGeometry stream{CRectInt{0, 0, 1920, 800}, 2.4f, 0};
  EXPECT_EQ(1.0f, PixelAspectRatio(stream));
  ExpectRect(ToSquarePixels(CRectInt{0, 0, 1920, 800}, stream), 0.0f, 0.0f, 1920.0f, 800.0f);
}

/*!
 * The region and its pixel aspect are one answer, and the reason they are taken together rather
 * than separately. A half side-by-side view is half the packing's width at the packing's display
 * ratio, so its pixels are twice as wide - measured with the packing's pixel aspect instead, a
 * scope picture in the view classifies as 1.2.
 */
TEST(TestGeometryTransforms, AStereoscopicViewCarriesItsOwnPixelAspect)
{
  const StreamGeometry sideBySide{MeasuredStreamGeometry("left_right", 1920, 1080, 16.0f / 9.0f)};
  EXPECT_EQ(CRectInt(0, 0, 960, 1080), sideBySide.coded);
  EXPECT_FLOAT_EQ(2.0f, PixelAspectRatio(sideBySide));

  const StreamGeometry topBottom{MeasuredStreamGeometry("top_bottom", 1920, 1080, 16.0f / 9.0f)};
  EXPECT_EQ(CRectInt(0, 0, 1920, 540), topBottom.coded);
  EXPECT_FLOAT_EQ(0.5f, PixelAspectRatio(topBottom));

  // Mono is the whole frame, and 16:9 coded at 16:9 is square pixels.
  const StreamGeometry mono{MeasuredStreamGeometry("mono", 1920, 1080, 16.0f / 9.0f)};
  EXPECT_EQ(CRectInt(0, 0, 1920, 1080), mono.coded);
  EXPECT_FLOAT_EQ(1.0f, PixelAspectRatio(mono));

  // A stream declaring no display ratio is taken as square pixels whatever it packs, so that
  // display space degenerates to coded space rather than to nothing.
  EXPECT_FLOAT_EQ(1.0f, PixelAspectRatio(MeasuredStreamGeometry("left_right", 1920, 1080, 0.0f)));
}

/*!
 * The renderer cuts its source to the rectangle measured from the frame it is drawing, which
 * is not the one the published answer describes - live detection stamps each picture with its
 * own. The ratio comes back with it, because what the picture is scaled to has to be the shape
 * of what was cut rather than of what was resolved.
 */
TEST(TestGeometryTransforms, TheCutFollowsTheFramesOwnMeasurement)
{
  RenderGeometry geometry;
  geometry.codedFrame = CRectInt{0, 0, 3840, 2160};
  geometry.par = 1.0f;
  geometry.aspect = 16.0f / 9.0f;

  const CRect source{0.0f, 0.0f, 3840.0f, 2160.0f};

  const ContentCut scope = CutToContent(geometry, CRectInt{0, 280, 3840, 1880}, source);
  ExpectRect(scope.source, 0.0f, 280.0f, 3840.0f, 1880.0f);
  EXPECT_NEAR(2.4f, scope.aspect, 0.01f);
}

/*!
 * Live detection off, or no reading taken yet. The published answer still stands, so the source
 * is cut to the rectangle the resolver settled on - returning it uncut while reporting the
 * resolved ratio would leave the coded bars on screen and then scale the picture as though they
 * had been removed, which squashes it by the difference between the two shapes.
 */
TEST(TestGeometryTransforms, WithNothingMeasuredOnTheFrameTheResolvedRectangleIsStillCut)
{
  RenderGeometry geometry;
  geometry.codedFrame = CRectInt{0, 0, 3840, 2160};
  geometry.par = 1.0f;
  geometry.aspect = 2.4f;

  // What the resolver settled on for the title: a 2.40 band inside a 16:9 frame.
  geometry.displayFrame = CRect{0.0f, 0.0f, 3840.0f, 2160.0f};
  geometry.displayRect = CRect{0.0f, 280.0f, 3840.0f, 1880.0f};

  const CRect source{0.0f, 0.0f, 3840.0f, 2160.0f};
  const ContentCut none = CutToContent(geometry, CRectInt{}, source);

  ExpectRect(none.source, 0.0f, 280.0f, 3840.0f, 1880.0f);
  EXPECT_FLOAT_EQ(2.4f, none.aspect);
}

/*!
 * A rotated stream is decoded upright and turned at draw time, so the frame's own measurement,
 * the coded frame and the source rectangle are all in the same unrotated space. The cut has to
 * leave them there: a quarter turn applied to it would put a letterbox crop down the sides. The
 * ratio stays upright too, as the resolved one is: the renderer applies the turn when it places
 * the picture.
 */
TEST(TestGeometryTransforms, ARotatedStreamIsCutInCodedSpace)
{
  RenderGeometry geometry;
  geometry.codedFrame = CRectInt{0, 0, 3840, 2160};
  geometry.par = 1.0f;
  geometry.aspect = 16.0f / 9.0f;

  const CRect source{0.0f, 0.0f, 3840.0f, 2160.0f};
  const CRectInt content{0, 280, 3840, 1880};

  for (const int orientation : {0, 90, 180, 270})
  {
    geometry.orientation = orientation;

    const ContentCut cut = CutToContent(geometry, content, source);
    ExpectRect(cut.source, 0.0f, 280.0f, 3840.0f, 1880.0f);
    EXPECT_NEAR(2.4f, cut.aspect, 0.01f) << "at " << orientation << " degrees";
  }
}

//! With no resolved rectangle either there is nothing to cut to, and the source stands.
TEST(TestGeometryTransforms, WithNoResolvedRectangleTheSourceIsLeftAlone)
{
  RenderGeometry geometry;
  geometry.codedFrame = CRectInt{0, 0, 3840, 2160};
  geometry.aspect = 16.0f / 9.0f;

  const CRect source{0.0f, 0.0f, 3840.0f, 2160.0f};
  const ContentCut none = CutToContent(geometry, CRectInt{}, source);

  ExpectRect(none.source, 0.0f, 0.0f, 3840.0f, 2160.0f);
  EXPECT_FLOAT_EQ(16.0f / 9.0f, none.aspect);
}

TEST(TestGeometryTransforms, AQuarterTurnTransposesTheRectangle)
{
  const CRect frame{0.0f, 0.0f, 3840.0f, 2160.0f};
  const CRect scope{0.0f, 280.0f, 3840.0f, 1880.0f};

  ExpectRect(Rotate(frame, frame, NormaliseRotation(90)), 0.0f, 0.0f, 2160.0f, 3840.0f);
  ExpectRect(Rotate(scope, frame, NormaliseRotation(90)), 280.0f, 0.0f, 1880.0f, 3840.0f);
  ExpectRect(Rotate(scope, frame, NormaliseRotation(180)), 0.0f, 280.0f, 3840.0f, 1880.0f);
  ExpectRect(Rotate(scope, frame, NormaliseRotation(270)), 280.0f, 0.0f, 1880.0f, 3840.0f);
}

TEST(TestGeometryTransforms, AnUnusableRotationIsTreatedAsUpright)
{
  const CRect frame{0.0f, 0.0f, 3840.0f, 2160.0f};

  EXPECT_EQ(0, NormaliseRotation(45));
  ExpectRect(Rotate(CRect{0.0f, 280.0f, 3840.0f, 1880.0f}, frame, NormaliseRotation(45)), 0.0f,
             280.0f, 3840.0f, 1880.0f);
}

TEST(TestGeometryTransforms, SideBySideSelectsOneView)
{
  const CRectInt view = StereoViewRect("left_right", 3840, 2160);

  EXPECT_EQ(0, view.x1);
  EXPECT_EQ(0, view.y1);
  EXPECT_EQ(1920, view.x2);
  EXPECT_EQ(2160, view.y2);

  EXPECT_EQ(view.x2, StereoViewRect("right_left", 3840, 2160).x2);
}

TEST(TestGeometryTransforms, TopAndBottomSelectsOneView)
{
  const CRectInt view = StereoViewRect("top_bottom", 3840, 2160);

  EXPECT_EQ(3840, view.x2);
  EXPECT_EQ(1080, view.y2);

  EXPECT_EQ(view.y2, StereoViewRect("bottom_top", 3840, 2160).y2);
}

TEST(TestGeometryTransforms, ViewsInFullSizeHaveAnotherRatioThanTheFrame)
{
  for (const bool stated : {false, true})
  {
    EXPECT_FLOAT_EQ(16.0f / 9.0f, StereoViewAspect("left_right", 3840.0f / 1080.0f, stated));
    EXPECT_FLOAT_EQ(2.4f, StereoViewAspect("right_left", 4.8f, stated));
    EXPECT_FLOAT_EQ(16.0f / 9.0f, StereoViewAspect("top_bottom", 1920.0f / 2160.0f, stated));
    EXPECT_FLOAT_EQ(1.2f, StereoViewAspect("bottom_top", 0.6f, stated));
  }
}

TEST(TestGeometryTransforms, ViewsInHalfSizeHaveTheRatioOfTheFrame)
{
  for (const bool stated : {false, true})
  {
    EXPECT_FLOAT_EQ(16.0f / 9.0f, StereoViewAspect("left_right", 16.0f / 9.0f, stated));
    EXPECT_FLOAT_EQ(2.4f, StereoViewAspect("left_right", 2.4f, stated));
    EXPECT_FLOAT_EQ(4.0f / 3.0f, StereoViewAspect("top_bottom", 4.0f / 3.0f, stated));
    EXPECT_FLOAT_EQ(2.76f, StereoViewAspect("top_bottom", 2.76f, stated));
    EXPECT_FLOAT_EQ(3.56f, StereoViewAspect("mono", 3.56f, stated));
  }
  EXPECT_FLOAT_EQ(1920.0f / 696.0f, StereoViewAspect("left_right", 1920.0f / 696.0f, true));
}

/*!
 * An unrecognised mode must be left whole rather than guessed at. Halving a mono frame
 * would report a pillarbox that is not there, and that is the direction that masks real
 * picture.
 */
TEST(TestGeometryTransforms, MonoAndUnknownModesAreLeftWhole)
{
  EXPECT_TRUE(StereoViewRect("", 3840, 2160).IsEmpty());
  EXPECT_TRUE(StereoViewRect("mono", 3840, 2160).IsEmpty());
  EXPECT_TRUE(StereoViewRect("block_lr", 3840, 2160).IsEmpty());
  EXPECT_TRUE(StereoViewRect("anaglyph_cyan_red", 3840, 2160).IsEmpty());
}

/*!
 * The region a measurement describes, which everything resolving one has to be told about.
 * StereoViewRect() answers "nothing to narrow" as an empty rectangle, and an empty rectangle
 * used as a frame is a frame with no picture in it - so the fallback belongs with the rule
 * rather than at each of the places that needs it.
 */
TEST(TestGeometryTransforms, TheMeasuredFrameIsOneViewOrTheWholeFrame)
{
  EXPECT_EQ(CRectInt(0, 0, 1920, 2160), MeasuredFrameRect("left_right", 3840, 2160));
  EXPECT_EQ(CRectInt(0, 0, 3840, 1080), MeasuredFrameRect("top_bottom", 3840, 2160));
  EXPECT_EQ(CRectInt(0, 0, 3840, 2160), MeasuredFrameRect("mono", 3840, 2160));
  EXPECT_EQ(CRectInt(0, 0, 3840, 2160), MeasuredFrameRect("", 3840, 2160));
  EXPECT_EQ(CRectInt(0, 0, 3840, 2160), MeasuredFrameRect("anaglyph_cyan_red", 3840, 2160));
}

/*!
 * The reduced-readback path detects on a small copy of the frame and returns to coded space
 * through ScaleRect. The 2.40 rectangle of a 4K frame read at 960 wide is the case that
 * ships: 960x540's scope rows are 70..470, and coded rows 280..1880 must come back exactly,
 * because the vocabulary entry's own rectangle is what the selector compares against.
 */
TEST(TestGeometryTransforms, ScaleRectReturnsAReducedReadingToCodedSpace)
{
  const CRectInt reduced{0, 70, 960, 470};
  const CRectInt coded = ScaleRect(reduced, 960, 540, 3840, 2160);

  EXPECT_EQ(0, coded.x1);
  EXPECT_EQ(280, coded.y1);
  EXPECT_EQ(3840, coded.x2);
  EXPECT_EQ(1880, coded.y2);
}

TEST(TestGeometryTransforms, ScaleRectRoundsToTheNearestPixel)
{
  // 1606 coded rows read at 402: one reduced row is 3.995 coded rows, so row 100 lands at
  // 399.5 and must round rather than truncate.
  const CRectInt reduced{0, 100, 960, 302};
  const CRectInt coded = ScaleRect(reduced, 960, 402, 3840, 1606);

  EXPECT_EQ(400, coded.y1);
  EXPECT_EQ(1206, coded.y2);
}

TEST(TestGeometryTransforms, ScaleRectLeavesADegenerateSpaceAlone)
{
  const CRectInt rect{1, 2, 3, 4};
  EXPECT_EQ(rect, ScaleRect(rect, 0, 540, 3840, 2160));
  EXPECT_EQ(rect, ScaleRect(rect, 960, 540, 0, 2160));
}

TEST(TestGeometryTransforms, StretchToFillTakesANearMissToTheScreen)
{
  constexpr float SCREEN = 16.0f / 9.0f;

  EXPECT_EQ(SCREEN, StretchToFill(1.85f, SCREEN, 0.1f));
  EXPECT_EQ(SCREEN, StretchToFill(1.66f, SCREEN, 0.1f));
  EXPECT_EQ(SCREEN, StretchToFill(SCREEN, SCREEN, 0.0f));
}

TEST(TestGeometryTransforms, StretchToFillLeavesAPictureThatWouldTakeMore)
{
  constexpr float SCREEN = 16.0f / 9.0f;

  EXPECT_EQ(std::nullopt, StretchToFill(2.40f, SCREEN, 0.1f));
  EXPECT_EQ(std::nullopt, StretchToFill(4.0f / 3.0f, SCREEN, 0.1f));
  EXPECT_EQ(std::nullopt, StretchToFill(1.85f, SCREEN, 0.0f));
  EXPECT_EQ(std::nullopt, StretchToFill(0.0f, SCREEN, 0.1f));
}

TEST(TestGeometryTransforms, TheMaskOpensToTheWidestStoredShape)
{
  // A 2.40 screen on 1920x1080 output.
  const CRect window{0.0f, 140.0f, 1920.0f, 940.0f};

  // The taller sections of a mixed title keep the height of the scope ones.
  EXPECT_EQ(window, MaskOpening(2.40f, 16.0f / 9.0f, window, 1.0f));
  EXPECT_EQ(window, MaskOpening(2.40f, 2.40f, window, 1.0f));

  ExpectRect(MaskOpening(16.0f / 9.0f, 4.0f / 3.0f, window, 1.0f), 248.89f, 140.0f, 1671.11f,
             940.0f);
}

TEST(TestGeometryTransforms, TheMaskOpensFurtherForAWiderPicture)
{
  const CRect window{0.0f, 140.0f, 1920.0f, 940.0f};

  // 4:3 read live where 1.29 is stored, as analogue blanking leaves it.
  ExpectRect(MaskOpening(1.29f, 4.0f / 3.0f, window, 1.0f), 426.67f, 140.0f, 1493.33f, 940.0f);

  EXPECT_EQ(window, MaskOpening(2.35f, 2.40f, window, 1.0f));
  EXPECT_EQ(window, MaskOpening(2.39f, 2.40f, window, 1.0f));
  EXPECT_EQ(FitAspect(1.85f, window), MaskOpening(1.84f, 1.85f, window, 1.0f));

  // The same screen on 1440x1080 output whose pixels are 4/3 wide.
  const CRect anamorphic{0.0f, 140.0f, 1440.0f, 940.0f};
  ExpectRect(MaskOpening(4.0f / 3.0f, 16.0f / 9.0f, anamorphic, 4.0f / 3.0f), 186.67f, 140.0f,
             1253.33f, 940.0f);
}

TEST(TestGeometryTransforms, AWiderPictureLeavesTheMaskItsHeight)
{
  const CRect scope{0.0f, 140.0f, 1920.0f, 940.0f};
  const CRect display{0.0f, 0.0f, 1920.0f, 1080.0f};

  EXPECT_EQ(scope, MaskOpening(16.0f / 9.0f, 2.76f, scope, 1.0f));
  EXPECT_EQ(display, MaskOpening(16.0f / 9.0f, 2.40f, display, 1.0f));
  ExpectRect(MaskOpening(4.0f / 3.0f, 16.0f / 9.0f, scope, 1.0f), 248.89f, 140.0f, 1671.11f,
             940.0f);
}

TEST(TestGeometryTransforms, APictureBarelyWiderThanStoredGetsItsOwnWidth)
{
  const CRect window{0.0f, 140.0f, 1920.0f, 940.0f};

  // 1920x817 and 1920x802, stored rounded to two decimals.
  ExpectRect(MaskOpening(2.35f, 1920.0f / 817.0f, window, 1.0f), 19.98f, 140.0f, 1900.02f, 940.0f);
  ExpectRect(MaskOpening(2.39f, 1920.0f / 802.0f, window, 1.0f), 2.39f, 140.0f, 1917.61f, 940.0f);
}

TEST(TestGeometryTransforms, AWindowAsWideAsTheMaskIsLeftToIt)
{
  const CRect window{0.0f, 0.0f, 1920.0f, 1080.0f};

  EXPECT_EQ(FitAspect(2.35f, window), MaskOpening(2.35f, 1920.0f / 817.0f, window, 1.0f));
  EXPECT_EQ(FitAspect(2.39f, window), MaskOpening(2.39f, 1920.0f / 802.0f, window, 1.0f));
  EXPECT_EQ(FitAspect(1.78f, window), MaskOpening(1.78f, 1920.0f / 1078.0f, window, 1.0f));
}

TEST(TestGeometryTransforms, APictureIsNeverSmallerInTheMaskOpeningThanInItsWindow)
{
  constexpr float RATIOS[] = {1.0f, 1.29f, 4.0f / 3.0f, 1.66f, 16.0f / 9.0f, 1.85f,
                              2.0f, 2.2f,  2.35f,       2.40f, 2.76f};
  const CRect windows[] = {{0.0f, 0.0f, 1920.0f, 1080.0f},
                           {0.0f, 140.0f, 1920.0f, 940.0f},
                           {240.0f, 0.0f, 1680.0f, 1080.0f}};

  for (const CRect& window : windows)
    for (const float pixelRatio : {1.0f, 4.0f / 3.0f})
      for (const float mask : RATIOS)
        for (const float picture : RATIOS)
        {
          SCOPED_TRACE(testing::Message()
                       << "mask " << mask << " picture " << picture << " window " << window.Width()
                       << "x" << window.Height() << " pixels " << pixelRatio);

          const CRect opening = MaskOpening(mask, picture, window, pixelRatio);
          const CRect masked = FitAspect(mask, window, pixelRatio);

          if (picture > mask)
          {
            // Drawn as without a mask, in an opening as high as the stored one.
            const CRect drawn = FitAspect(picture, opening, pixelRatio);
            const CRect unmasked = FitAspect(picture, window, pixelRatio);
            ExpectRect(drawn, unmasked.x1, unmasked.y1, unmasked.x2, unmasked.y2);
            EXPECT_FLOAT_EQ(masked.Height(), opening.Height());
            EXPECT_FLOAT_EQ(masked.y1, opening.y1);
          }
          else
          {
            EXPECT_EQ(masked, opening);
          }
        }
}

TEST(TestGeometryTransforms, FitAspectFitsADisplayRatioToWidePixels)
{
  // A 2.40 raster on 1440x1080 output whose pixels are 4/3 wide.
  const CRect raster{0.0f, 140.0f, 1440.0f, 940.0f};
  constexpr float PIXEL_RATIO = 4.0f / 3.0f;

  EXPECT_EQ(raster, FitAspect(2.40f, raster, PIXEL_RATIO));

  const CRect fitted = FitAspect(16.0f / 9.0f, raster, PIXEL_RATIO);
  EXPECT_NEAR(186.67f, fitted.x1, 0.01f);
  EXPECT_FLOAT_EQ(140.0f, fitted.y1);
  EXPECT_NEAR(1253.33f, fitted.x2, 0.01f);
  EXPECT_FLOAT_EQ(940.0f, fitted.y2);
}

TEST(TestGeometryTransforms, FitAspectFitsAnImageToWidePixels)
{
  // A 2400x1000 surround image on 1440x1080 output whose pixels are 4/3 wide: 1920x800 on the
  // screen, so 1440 output pixels across. Taken at square pixels it would be 600 tall.
  const CRect output{0.0f, 0.0f, 1440.0f, 1080.0f};

  const CRect fitted = FitAspect(2400.0f / 1000.0f, output, 4.0f / 3.0f);

  EXPECT_FLOAT_EQ(0.0f, fitted.x1);
  EXPECT_FLOAT_EQ(140.0f, fitted.y1);
  EXPECT_FLOAT_EQ(1440.0f, fitted.x2);
  EXPECT_FLOAT_EQ(940.0f, fitted.y2);
}
