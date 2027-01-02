/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"
#include "video/geometry/ContentBarDetector.h"

#include <optional>
#include <string>
#include <vector>

namespace KODI::VIDEO::GEOMETRY
{

//! \brief What a live reading has to clear before it is served, counted in frames.
struct LiveSelectorParams
{
  //! \brief Edges closer together than this are the same edge, in coded pixels. Must stay under
  //! the gap between neighbouring vocabulary entries, which is what it is compared between.
  unsigned int jitterFloor{8};

  //! \brief Frames a reading must persist before it is served. One that gains picture is served
  //! at once, unless it also loses some or is in the other SD shape. Then it has to gain more
  //! than the matching tolerance and the jitter floor. A gain to a neighbouring ratio is served
  //! after this many frames, unless as many frames of another shape come first.
  unsigned int narrowFrames{5};
};

//! \brief A shape to serve, in coded space.
struct LiveGeometryReading
{
  CRectInt rect;

  bool varies{false}; //!< more than one shape has been served this playback

  //! \brief What the pixel aspect was multiplied by to read the frame as the other SD shape,
  //! or 1 when the stream's own flag held.
  float frameCorrection{1.0f};
};

/*!
 * \brief Says which shape is on screen, this frame. Pure and clockless.
 *
 * Each reading resolves against the whole vocabulary and what is served is the entry's own
 * rectangle, so two frames of one section give the identical rectangle however much the
 * boundary wandered. A reading matching no real ratio is refused. A stream opening and a seek
 * both serve the first reading that follows them.
 */
class CLiveGeometrySelector
{
public:
  explicit CLiveGeometrySelector(const LiveSelectorParams& params = {});

  //! \brief Describe the stream being read, discarding all state including what was served.
  //! \p coded is the analysed region, \p par the width of a coded pixel in display pixels.
  void Configure(const CRectInt& coded, float par, float atRestAspect = 0.0f);

  //! \return a shape to serve, or nothing when what is already served still describes the frame
  std::optional<LiveGeometryReading> Feed(const DetectionResult& sample);

  //! \brief Adopt new rules without touching the state.
  void SetParams(const LiveSelectorParams& params) { m_params = params; }

  //! \brief The play position moved, so the next reading is served whatever it is.
  void ResetForSeek();

  bool HasPublished() const { return m_published.has_value(); }

  //! \brief The shape in force, for stamping onto the frame it was read from.
  const std::optional<CRectInt>& Published() const { return m_published; }

  //! \brief The distinct shapes served this playback, which varies is decided from. For tests
  //! only.
  const std::vector<CRectInt>& Shapes() const { return m_shapes; }

  //! \brief One line of state for the player's debug overlay.
  std::string Describe() const;

private:
  struct Snapped
  {
    CRectInt rect;
    float frameCorrection{1.0f};
  };

  struct Run
  {
    CRectInt rect;
    unsigned int frames{0};
    Snapped widest; //!< the reading that loses least picture, which is the one to serve
    unsigned int against{0}; //!< frames of another shape since a gain began to be counted
  };

  //! \brief The rectangle of \p displayRatio inside the coded frame, whose pixels are \p par
  //! wide.
  CRectInt Fit(float displayRatio, float par) const;
  bool SameEdges(const CRectInt& a, const CRectInt& b) const;
  bool LosesPicture(const CRectInt& rect) const;
  bool GainsPicture(const CRectInt& rect) const;
  //! \brief Whether \p reading is larger than what is served by more than \p tolerance.
  bool Outgrows(const CRectInt& reading, float tolerance) const;
  //! \brief Whether \p reading gains picture over what is served, and by more than the matching
  //! tolerance and the jitter floor where it also loses some.
  bool Widens(const CRectInt& reading) const;
  std::optional<Snapped> Snap(const CRectInt& rect);

  //! \brief Count a frame of another shape against the gain, which is given up after as many
  //! frames as it needs itself.
  void CountAgainstGain();

  //! \brief Serve \p snapped, which is always a reading.
  LiveGeometryReading Publish(const Snapped& snapped);

  LiveSelectorParams m_params;

  CRectInt m_coded;
  float m_par{1.0f};
  bool m_configured{false};
  float m_atRestAspect{0.0f};

  //! \brief What reads this SD frame as the other SD shape, or zero when it is not one.
  float m_otherShape{0.0f};

  std::optional<CRectInt> m_published;
  float m_publishedCorrection{1.0f};
  std::optional<Run> m_run;
  std::optional<Run> m_gain; //!< a gain to a neighbouring ratio
  std::vector<CRectInt> m_shapes; //!< distinct shapes served this playback

  //! \brief Playback jumped; the next reading is authoritative rather than a change to justify.
  bool m_resync{false};

  unsigned int m_degenerate{0}; //!< frames carrying no reading at all
  unsigned int m_implausible{0}; //!< frames corresponding to no real ratio
  unsigned int m_unconfident{0}; //!< frames the detector had no confidence in
  unsigned int m_inset{0}; //!< frames composed inside the served shape
};

} // namespace KODI::VIDEO::GEOMETRY
