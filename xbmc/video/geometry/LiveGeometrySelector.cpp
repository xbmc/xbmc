/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LiveGeometrySelector.h"

#include "utils/AspectRatioVocabulary.h"
#include "utils/StringUtils.h"
#include "video/geometry/ContentGeometryCombiner.h"
#include "video/geometry/GeometryTransforms.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace KODI::UTILS;

namespace KODI::VIDEO::GEOMETRY
{

namespace
{

//! \brief The tallest frame read as SD, which is where a broadcast flags the wrong shape.
constexpr int SD_MAX_HEIGHT = 576;

//! \brief How close a frame has to be to 16:9 or 4:3 to count as that SD shape, in log space.
constexpr float SD_SHAPE_TOLERANCE = 0.01f;

//! \brief How far a picture read as the other SD shape may be from an entry, in log space.
//! Wider than the vocabulary's own: a misflagged channel's letterbox is rarely exact.
constexpr float OTHER_SHAPE_TOLERANCE = 0.05f;

//! \brief How far apart two ratios can be and still be neighbours, which takes in 1.90 and 2.00.
constexpr float NEIGHBOUR_DISTANCE = 0.055f;

//! \brief How far below 4:3 the blanking of an analogue recording may take its picture, in log
//! space. No other entry is that close below 4:3.
constexpr float BLANKING_TOLERANCE = 0.045f;

} // unnamed namespace

CLiveGeometrySelector::CLiveGeometrySelector(const LiveSelectorParams& params) : m_params(params)
{
}

void CLiveGeometrySelector::Configure(const CRectInt& coded, float par, float atRestAspect)
{
  m_coded = coded;
  m_par = par > 0.0f ? par : 1.0f;
  m_configured = !coded.IsEmpty();
  m_atRestAspect = atRestAspect;

  m_otherShape = 0.0f;
  if (m_configured && coded.Height() <= SD_MAX_HEIGHT)
  {
    const float shown =
        static_cast<float>(coded.Width()) * m_par / static_cast<float>(coded.Height());
    if (CAspectRatioVocabulary::Distance(shown, 16.0f / 9.0f) <= SD_SHAPE_TOLERANCE)
      m_otherShape = 0.75f;
    else if (CAspectRatioVocabulary::Distance(shown, 4.0f / 3.0f) <= SD_SHAPE_TOLERANCE)
      m_otherShape = 4.0f / 3.0f;
  }

  m_published.reset();
  m_publishedCorrection = 1.0f;
  m_run.reset();
  m_gain.reset();
  m_shapes.clear();
  m_resync = false;
  m_degenerate = 0;
  m_implausible = 0;
  m_unconfident = 0;
  m_inset = 0;
}

void CLiveGeometrySelector::ResetForSeek()
{
  m_run.reset();
  m_gain.reset();
  m_resync = true;
}

bool CLiveGeometrySelector::SameEdges(const CRectInt& a, const CRectInt& b) const
{
  // Entry rectangles on both sides, never readings.
  return EdgesWithin(a, b, m_params.jitterFloor);
}

bool CLiveGeometrySelector::LosesPicture(const CRectInt& rect) const
{
  const CRectInt& base = m_published ? *m_published : m_coded;
  const int floor = static_cast<int>(m_params.jitterFloor);

  // Positive is inward: less picture on that edge than is being served. Inward on one axis and
  // outward on the other still counts.
  return rect.x1 - base.x1 > floor || rect.y1 - base.y1 > floor || base.x2 - rect.x2 > floor ||
         base.y2 - rect.y2 > floor;
}

bool CLiveGeometrySelector::GainsPicture(const CRectInt& rect) const
{
  const CRectInt& base = m_published ? *m_published : m_coded;
  const int floor = static_cast<int>(m_params.jitterFloor);

  // Positive is outward: more picture on that edge than what is being served.
  return base.x1 - rect.x1 > floor || base.y1 - rect.y1 > floor || rect.x2 - base.x2 > floor ||
         rect.y2 - base.y2 > floor;
}

bool CLiveGeometrySelector::Outgrows(const CRectInt& reading, float tolerance) const
{
  const CRectInt& base = m_published ? *m_published : m_coded;
  const auto grows = [this, slack = std::exp(tolerance)](int read, int served)
  {
    return static_cast<float>(read) >
           static_cast<float>(served) * slack + static_cast<float>(m_params.jitterFloor);
  };
  return grows(reading.Width(), base.Width()) || grows(reading.Height(), base.Height());
}

bool CLiveGeometrySelector::Widens(const CRectInt& reading) const
{
  if (!GainsPicture(reading))
    return false;

  // The thinnest bar the detector reports is as wide as what passes for jitter at an edge.
  const CRectInt& base = m_published ? *m_published : m_coded;
  const int floor = static_cast<int>(m_params.jitterFloor);
  if (reading.x1 - base.x1 < floor && reading.y1 - base.y1 < floor &&
      base.x2 - reading.x2 < floor && base.y2 - reading.y2 < floor)
    return true;

  // What is served can lie inside the picture by the matching tolerance, so a reading that is
  // smaller on the other axis has to gain more than that.
  return Outgrows(reading, m_publishedCorrection != 1.0f ? OTHER_SHAPE_TOLERANCE
                                                         : CAspectRatioVocabulary::Tolerance());
}

std::optional<CLiveGeometrySelector::Snapped> CLiveGeometrySelector::Snap(const CRectInt& rect)
{
  // Judged on the display ratio.
  const float ratio = static_cast<float>(rect.Width()) * m_par / static_cast<float>(rect.Height());

  // The ratio alone: nothing here reads a label or a name.
  if (const std::optional<float> resolved =
          CAspectRatioVocabulary::ResolveRatio(ratio, AspectRatioUse::Detect, m_atRestAspect))
    return Snapped{Fit(*resolved, m_par), 1.0f};

  // An analogue 4:3 recording can carry blanking at its sides, which reads as bar. An SD frame
  // flagged 4:3 keeps its flag here.
  constexpr float VIDEO_RATIO = 4.0f / 3.0f;
  if (ratio < VIDEO_RATIO &&
      CAspectRatioVocabulary::Distance(ratio, VIDEO_RATIO) <= BLANKING_TOLERANCE)
  {
    if (const std::optional<float> resolved =
            CAspectRatioVocabulary::ResolveRatio(VIDEO_RATIO, AspectRatioUse::Detect, 0.0f, 0.01f))
    {
      // 4:3 has to hold all of the picture read, or serving it would cut some of it off.
      const CRectInt fitted = Fit(*resolved, m_par);
      if (fitted.x1 <= rect.x1 && fitted.y1 <= rect.y1 && fitted.x2 >= rect.x2 &&
          fitted.y2 >= rect.y2)
        return Snapped{fitted, 1.0f};
    }
  }

  // A picture of no real ratio in an SD frame is the frame flagged with the wrong shape when,
  // read as the other one, it is near a real ratio.
  if (m_otherShape > 0.0f)
  {
    if (const std::optional<float> resolved = CAspectRatioVocabulary::ResolveRatio(
            ratio * m_otherShape, AspectRatioUse::Detect, m_atRestAspect, OTHER_SHAPE_TOLERANCE))
      return Snapped{Fit(*resolved, m_par * m_otherShape), m_otherShape};
  }

  // No real ratio is this shape, so it is a detector failure rather than a discovery.
  ++m_implausible;
  return std::nullopt;
}

CRectInt CLiveGeometrySelector::Fit(float displayRatio, float par) const
{
  // The rectangle is expressed in coded pixels, so the ratio to fit is the display ratio
  // taken back through the pixel aspect.
  const CRect fitted = FitAspect(displayRatio / par, CRect{m_coded});

  return CRectInt{
      static_cast<int>(std::lround(fitted.x1)), static_cast<int>(std::lround(fitted.y1)),
      static_cast<int>(std::lround(fitted.x2)), static_cast<int>(std::lround(fitted.y2))};
}

LiveGeometryReading CLiveGeometrySelector::Publish(const Snapped& snapped)
{
  const CRectInt& rect = snapped.rect;
  m_published = rect;
  m_publishedCorrection = snapped.frameCorrection;
  m_resync = false;
  m_run.reset();
  m_gain.reset();

  const auto known =
      std::find_if(m_shapes.begin(), m_shapes.end(),
                   [this, &rect](const CRectInt& shape) { return SameEdges(shape, rect); });
  if (known == m_shapes.end())
    m_shapes.push_back(rect);

  return {rect, m_shapes.size() > 1, snapped.frameCorrection};
}

void CLiveGeometrySelector::CountAgainstGain()
{
  if (m_gain && ++m_gain->against >= m_params.narrowFrames)
    m_gain.reset();
}

std::optional<LiveGeometryReading> CLiveGeometrySelector::Feed(const DetectionResult& sample)
{
  if (!m_configured)
    return std::nullopt;

  // A cut to black carries no reading: it neither confirms a run nor starts it over.
  if (sample.degenerate || sample.rect.IsEmpty())
  {
    ++m_degenerate;
    return std::nullopt;
  }

  if (sample.confidence < MIN_CORROBORATING_CONFIDENCE)
  {
    ++m_unconfident;
    return std::nullopt;
  }

  const std::optional<Snapped> candidate = Snap(sample.rect);
  if (!candidate)
    return std::nullopt;

  // Widening counts only when the reading itself widens.
  if (m_published && GainsPicture(candidate->rect) && !GainsPicture(sample.rect))
  {
    ++m_inset;
    return std::nullopt;
  }

  const bool alreadyServed = m_published && SameEdges(candidate->rect, *m_published) &&
                             candidate->frameCorrection == m_publishedCorrection;

  if (m_resync)
  {
    m_resync = false;
    m_run.reset();
    m_gain.reset();
    if (alreadyServed)
      return std::nullopt;
    return Publish(*candidate);
  }

  // The opening frame of a stream, with nothing established to weigh it against.
  if (!m_published)
    return Publish(*candidate);

  if (alreadyServed)
  {
    m_run.reset();

    // A picture between two neighbouring ratios reads as either one, and the wider one is to be
    // served. A bar missing from the odd frame is outnumbered instead.
    CountAgainstGain();
    return std::nullopt;
  }

  // A reading in the other SD shape is a different picture even where the edges agree.
  const bool reshaped = candidate->frameCorrection != m_publishedCorrection &&
                        !Outgrows(sample.rect, OTHER_SHAPE_TOLERANCE);

  const auto ratio = [](const CRectInt& rect)
  { return static_cast<float>(rect.Width()) / static_cast<float>(rect.Height()); };

  // A picture between two neighbouring ratios can read as either one from frame to frame. Each
  // is within the matching tolerance of its reading, so they are at most twice that apart, and
  // a little more once rounded to whole pixels.
  const float matched{candidate->frameCorrection != 1.0f ? OTHER_SHAPE_TOLERANCE
                                                         : CAspectRatioVocabulary::Tolerance()};
  const float tolerance{2.0f * matched + 0.01f};

  // The bars between neighbouring ratios are thin, and one line that does not read as a bar
  // loses the detector a thin bar.
  const bool neighbour =
      candidate->frameCorrection == m_publishedCorrection &&
      CAspectRatioVocabulary::Distance(ratio(candidate->rect), ratio(*m_published)) <=
          std::max(tolerance, NEIGHBOUR_DISTANCE);

  // Losing picture on one axis while gaining it on the other is a wider picture, if the reading
  // gains more than a dark frame can. Otherwise it has to last like a narrower one, and so does
  // a gain that reaches no further than a neighbouring ratio.
  const bool gains = GainsPicture(candidate->rect);
  if (reshaped || (gains ? neighbour || !Widens(sample.rect) : LosesPicture(candidate->rect)))
  {
    const auto continues = [&](const std::optional<Run>& run)
    {
      return run && candidate->frameCorrection == run->widest.frameCorrection &&
             CAspectRatioVocabulary::Distance(ratio(candidate->rect), ratio(run->rect)) <=
                 tolerance;
    };

    // A dark column at a side does not take a reading out of the gain it resolves to, whether
    // it comes before the first clean frame of that gain or after it.
    const bool gainsNeighbour = gains && neighbour && (Widens(sample.rect) || continues(m_gain));

    // The gain and a narrower picture are counted side by side. A frame of the gain starts the
    // narrower count over, and a narrower frame speaks against the gain as the served shape does.
    std::optional<Run>& run = gainsNeighbour ? m_gain : m_run;
    if (gainsNeighbour)
    {
      if (!m_gain && continues(m_run) && GainsPicture(m_run->widest.rect))
        m_gain = m_run;
      m_run.reset();
    }
    else
      CountAgainstGain();

    if (continues(run))
    {
      ++run->frames;
      if (candidate->rect.Area() > run->widest.rect.Area())
        run->widest = *candidate;
    }
    else
      run = Run{candidate->rect, 1, *candidate};

    if (run->frames < m_params.narrowFrames)
      return std::nullopt;

    // Dark rows can pass for bars, so any one reading may be too narrow.
    const Snapped widest{run->widest};
    return Publish(widest);
  }

  return Publish(*candidate);
}

std::string CLiveGeometrySelector::Describe() const
{
  if (!m_configured)
    return "waiting for a frame";

  std::string state;
  if (m_published)
    state = StringUtils::Format("{}x{} at {},{}{}", m_published->Width(), m_published->Height(),
                                m_published->x1, m_published->y1,
                                m_publishedCorrection != 1.0f ? " in the other SD shape" : "");
  else
    state = "no reading yet";

  if (m_gain)
    state += StringUtils::Format(", gaining picture {}/{} frames", m_gain->frames,
                                 m_params.narrowFrames);
  if (m_run)
    state +=
        StringUtils::Format(", losing picture {}/{} frames", m_run->frames, m_params.narrowFrames);

  if (m_degenerate > 0 || m_implausible > 0 || m_unconfident > 0 || m_inset > 0)
    state += StringUtils::Format(", dropped {} dark / {} implausible / {} unconfident / {} inset",
                                 m_degenerate, m_implausible, m_unconfident, m_inset);

  return state;
}

} // namespace KODI::VIDEO::GEOMETRY
