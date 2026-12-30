/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "EffectiveGeometry.h"

#include "utils/AspectRatioVocabulary.h"

#include <algorithm>
#include <optional>
#include <utility>

using namespace KODI::UTILS;

namespace KODI::VIDEO::GEOMETRY
{

namespace
{

//! \brief What the measurement in force resolves to, before any declaration is applied.
struct ResolvedMeasurement
{
  CRect upright; //!< the frame itself when nothing was measured or the measurement was rejected
  GeometrySource source{GeometrySource::Container};
  bool varies{false};
  bool stale{false};
  bool rejected{false};
  float reading{0.0f}; //!< the measured ratio as the viewer sees it
  ContentAspect entry; //!< what the reading resolved to
};

//! \brief A ratio's label and name, both empty when it matches no entry. Not Label() and
//! Name(), which answer with the nearest entry and never reject.
void PublishRatio(float aspect, std::string& label, std::string& name)
{
  const std::optional<AspectRatioEntry> entry{CAspectRatioVocabulary::Match(aspect)};
  label = entry ? entry->label : std::string{};
  name = entry ? entry->name : std::string{};
}

bool LiveInForce(const GeometryInputs& inputs)
{
  return inputs.hasLive && inputs.live.hasReading;
}

//! \brief The stream as resolved, its flag replaced while a live reading of the frame as the
//! other SD shape is in force.
StreamGeometry StreamInForce(const GeometryInputs& inputs)
{
  StreamGeometry stream{inputs.stream};
  if (LiveInForce(inputs))
    stream.displayAspect *= inputs.liveFrameCorrection;
  return stream;
}

/*!
 * \brief Resolve the live reading, else the stored one, against the vocabulary. The sections
 * are published rather than resolved from, so this does not touch them.
 * \param frame the coded frame with its pixel aspect undone, which \p upright is a region of
 */
ResolvedMeasurement ResolveMeasurement(const GeometryInputs& inputs,
                                       const StreamGeometry& stream,
                                       const CRect& frame)
{
  ResolvedMeasurement resolved;
  resolved.upright = frame;

  const bool envelope{inputs.policy == VariableGeometryPolicy::Envelope};
  CRect candidate;
  GeometrySource measured = GeometrySource::Container;
  bool varies{false};
  float judgedThrough{1.0f};

  if (LiveInForce(inputs))
  {
    candidate = ToSquarePixels(inputs.live.rect, stream);
    measured = GeometrySource::Live;
    varies = inputs.live.varies;
    judgedThrough = inputs.livePixelRatio;
  }
  else if (inputs.cached.HasRecord() && inputs.cached.record.HasReading())
  {
    // The stored ratios, fitted into this stream's frame; the envelope is their union.
    const std::vector<float>& aspects = inputs.cached.record.aspects;
    candidate = FitAspect(aspects.front(), frame);
    if (envelope)
    {
      for (const float aspect : aspects)
        candidate.Union(FitAspect(aspect, frame));
    }
    measured = GeometrySource::Cached;
    varies = inputs.cached.record.Varies();
    resolved.stale = inputs.cached.state == ContentGeometryState::STALE;
  }
  else
  {
    return resolved;
  }

  // The answer is the matched ratio's rectangle, centred, after pixel-aspect correction.
  resolved.reading = AspectOf(candidate) * judgedThrough;
  const std::optional<AspectRatioEntry> entry = CAspectRatioVocabulary::Resolve(
      resolved.reading, AspectRatioUse::Detect, inputs.atRestAspect);
  if (!entry)
  {
    // A measurement matching no real ratio is a failed measurement, so the frame stands.
    resolved.stale = false;
    resolved.rejected = true;
    return resolved;
  }

  resolved.upright = FitAspect(entry->ratio / judgedThrough, frame);
  resolved.source = measured;
  resolved.varies = varies;
  resolved.entry = {entry->label, entry->name};
  return resolved;
}

//! \brief The ratio \p measurement shows. A scan and a live reading of one picture can resolve
//! to neighbouring entries, so a stored ratio close enough names it.
ContentAspect LiveAspect(const ResolvedMeasurement& measurement,
                         const std::vector<GeometrySection>& sections)
{
  const auto stored = [&sections](float ratio)
  {
    const GeometrySection* match{nullptr};
    // Wider than the gaps 1.33/1.37, 1.85/1.90 and 2.35/2.40, narrower than 1.78/1.85.
    float closest{std::max(0.03f, CAspectRatioVocabulary::Tolerance())};
    for (const GeometrySection& section : sections)
    {
      const float distance{CAspectRatioVocabulary::Distance(ratio, section.aspect)};
      if (!section.label.empty() && distance <= closest)
      {
        closest = distance;
        match = &section;
      }
    }
    return match;
  };

  const float own{AspectOf(measurement.upright)};
  if (const GeometrySection* match{stored(own)})
    return {match->label, match->name};

  ContentAspect live;
  PublishRatio(own, live.label, live.name);
  return live.label.empty() ? measurement.entry : live;
}

} // unnamed namespace

RenderGeometry RenderGeometryOf(const EffectiveGeometry& geometry)
{
  return {geometry.codedFrame, geometry.displayFrame, geometry.displayRect,
          geometry.aspect,     geometry.par,          geometry.orientation};
}

CRect PictureOnScreen(const RenderGeometry& geometry, const CRect& source, const CRect& dest)
{
  const CRect coded{geometry.codedFrame};
  if (geometry.displayFrame.Width() <= 0.0f || geometry.displayFrame.Height() <= 0.0f ||
      coded.Width() <= 0.0f || coded.Height() <= 0.0f || source.Width() <= 0.0f ||
      source.Height() <= 0.0f)
    return dest;

  // Only the part of the content the renderer drew.
  CRect content = SourceRect(geometry, coded);
  content.Intersect(source);

  const CRect unit{0.0f, 0.0f, 1.0f, 1.0f};
  const CRect fraction =
      Rotate(FractionOf(content, source), unit, NormaliseRotation(geometry.orientation));

  return FromFraction(fraction, dest);
}

GeometryInputs InputsForStream(const GeometryInputs& inputs, int videoStream)
{
  if (videoStream <= 0)
    return inputs;

  GeometryInputs withheld{inputs};
  withheld.cached = {};
  return withheld;
}

EffectiveGeometry ResolveEffectiveGeometry(const GeometryInputs& inputs)
{
  EffectiveGeometry result;
  const StreamGeometry stream{StreamInForce(inputs)};
  result.codedFrame = stream.coded;
  result.par = PixelAspectRatio(stream);
  result.orientation = NormaliseRotation(stream.orientation);

  // Everything is decided upright; the turn is applied once, at the end.
  const CRect frame = ToSquarePixels(stream.coded, stream);

  result.displayFrame = Rotate(frame, frame, result.orientation);

  // A section matching no entry is still published at its own ratio.
  const std::vector<float> aspects{inputs.cached.HasRecord() ? inputs.cached.record.aspects
                                                             : std::vector<float>{}};
  result.sections.reserve(aspects.size());
  bool undetectable{false};
  for (const float aspect : aspects)
  {
    GeometrySection published;
    const std::optional<AspectRatioEntry> entry =
        CAspectRatioVocabulary::Resolve(aspect, AspectRatioUse::Detect, inputs.atRestAspect);
    if (entry)
    {
      published.aspect = entry->ratio;
      published.label = entry->label;
      published.name = entry->name;
    }
    else
    {
      published.aspect = aspect;
      PublishRatio(published.aspect, published.label, published.name);
      // Live detection never answers with a ratio on no entry either.
      undetectable = true;
    }
    published.displayRect = Rotate(FitAspect(published.aspect, frame), frame, result.orientation);
    result.sections.push_back(std::move(published));
  }

  const ResolvedMeasurement measurement = ResolveMeasurement(inputs, stream, frame);
  CRect upright = measurement.upright;
  result.source = measurement.source;
  result.varies = measurement.varies;
  result.stale = measurement.stale;
  result.rejected = measurement.rejected;
  // Live detection never answers with some ratios, such as 2.76, and keeps the reading before.
  // And what is read through a pixel ratio, which a stretching view mode sets, is not what the
  // film was shot at. Only rounding is allowed for.
  const bool stretched{CAspectRatioVocabulary::Distance(inputs.livePixelRatio, 1.0f) > 0.001f};
  // A rightly flagged SD frame can pass for a wrongly flagged one, and what is stored does not
  // tell them apart.
  const bool corrected{inputs.liveFrameCorrection != 1.0f};
  if (result.source == GeometrySource::Live && !undetectable && !stretched && !corrected)
    result.live = LiveAspect(measurement, result.sections);

  result.detectedAspect = result.source == GeometrySource::Container ? 0.0f : AspectOf(upright);

  // Nothing measured may override a declaration, and the plausibility gate does not apply.
  if (inputs.declaredAspect > 0.0f)
  {
    upright = FitAspect(inputs.declaredAspect, frame);
    result.source = GeometrySource::Declared;

    result.stale = false;
    result.rejected = false;
  }

  result.aspect = AspectOf(upright);
  PublishRatio(result.aspect, result.label, result.name);
  result.displayRect = Rotate(upright, frame, result.orientation);
  return result;
}

float ResolveDetectedAspect(const GeometryInputs& inputs)
{
  // Only the measurement decides this, so the sections and the labelling are not resolved.
  const StreamGeometry stream{StreamInForce(inputs)};
  const CRect frame = ToSquarePixels(stream.coded, stream);
  const ResolvedMeasurement measurement = ResolveMeasurement(inputs, stream, frame);

  return measurement.source == GeometrySource::Container ? 0.0f : AspectOf(measurement.upright);
}

const char* GeometrySourceName(GeometrySource source)
{
  switch (source)
  {
    case GeometrySource::Declared:
      return "declared";
    case GeometrySource::Live:
      return "live";
    case GeometrySource::Cached:
      return "cached";
    case GeometrySource::Container:
    default:
      return "container";
  }
}

ContentAspectSet ContentAspectsOf(const EffectiveGeometry& geometry)
{
  ContentAspectSet set;

  if (geometry.source == GeometrySource::Container)
    return set;

  // varies comes from the measurement rather than the size of this set: a title can move
  // between two stretches shot at the same ratio.
  set.varies = geometry.varies;
  set.source = geometry.source;

  // The stored sections do not tell which of them is on screen.
  const bool live{geometry.source == GeometrySource::Live && !geometry.live.label.empty()};
  if (live)
    set.aspects.push_back(geometry.live);

  for (const GeometrySection& section : geometry.sections)
  {
    const auto same = [&section](const ContentAspect& held) { return held.label == section.label; };
    if (std::none_of(set.aspects.begin(), set.aspects.end(), same))
      set.aspects.emplace_back(ContentAspect{section.label, section.name});
  }

  // Nothing retained which shapes the title was measured in.
  if (set.aspects.empty())
    set.aspects.emplace_back(ContentAspect{geometry.label, geometry.name});

  return set;
}

} // namespace KODI::VIDEO::GEOMETRY
