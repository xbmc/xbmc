/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ContentBarDetector.h"

#include "ContentBarHistogram.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <optional>

namespace KODI::VIDEO::GEOMETRY
{

namespace
{

//! \brief A strided run of samples through one plane, in 8-bit equivalent buckets. Templated
//! on sample width so the per-sample path has no depth branch.
template<typename T>
class CSampleLine
{
public:
  CSampleLine() = default;

  CSampleLine(const PlaneRef& plane,
              unsigned int shift,
              std::ptrdiff_t origin,
              std::ptrdiff_t step,
              unsigned int count)
    : m_base(plane.data),
      m_shift(shift),
      m_origin(origin),
      m_step(step),
      m_count(count)
  {
  }

  unsigned int Count() const { return m_count; }

  unsigned int operator[](unsigned int index) const
  {
    const T* sample =
        reinterpret_cast<const T*>(m_base + m_origin + static_cast<std::ptrdiff_t>(index) * m_step);
    // A sample above the declared depth reads as the top bucket rather than past the histogram
    return std::min(static_cast<unsigned int>(*sample) >> m_shift, BUCKET_COUNT - 1);
  }

private:
  const uint8_t* m_base{nullptr};
  unsigned int m_shift{0};
  std::ptrdiff_t m_origin{0};
  std::ptrdiff_t m_step{0};
  unsigned int m_count{0};
};

//! \brief Identifies one line of the frame: a row, or a column, and the span walked along it.
struct LineSpec
{
  bool row{true};
  unsigned int index{0}; //!< row number, or column number
  unsigned int begin{0}; //!< inclusive start along the line
  unsigned int end{0}; //!< exclusive end along the line
};

enum class LineClass
{
  Bar,
  Overlay,
  Picture,
};

struct LineOutcome
{
  LineClass classification{LineClass::Picture};
  unsigned int high{0}; //!< p99.5 of the bar portion
  unsigned int spread{0}; //!< interquartile range of the bar portion
};

//! \brief Per-edge boundary sharpness. A letterbox boundary is a large luma step across most
//! of the boundary; a dark scene's is a small step over a fraction of it.
struct EdgeMetrics
{
  bool measured{false}; //!< false when this edge has no bar at all, so no boundary exists
  unsigned int thickness{0}; //!< bar lines removed on this edge
  float step{0.0f}; //!< luma step across the boundary as a fraction of full scale
  float coverage{0.0f}; //!< fraction of the boundary showing that step
};

//! \brief The robust statistics a line is judged dark-and-flat by.
struct LineStats
{
  unsigned int low{0}; //!< p0.5
  unsigned int spread{0}; //!< interquartile range
  unsigned int high{0}; //!< p99.5
};

LineStats RobustStats(const CHistogram& histogram)
{
  const std::array<unsigned int, 4> quantiles{
      histogram.Percentiles(std::array<double, 4>{0.005, 0.25, 0.75, 0.995})};
  return {quantiles[0], quantiles[2] - quantiles[1], quantiles[3]};
}

template<typename T>
class CDetector
{
public:
  CDetector(const FrameRef& frame, const DetectorParams& params);

  DetectionResult Run();

private:
  CSampleLine<T> Luma(const LineSpec& line) const;
  CSampleLine<T> Chroma(const PlaneRef& plane, const LineSpec& line) const;

  LineOutcome Classify(const LineSpec& line);
  bool ChromaIsNeutral(const LineSpec& line);
  //! \p boxed when there are bars on both axes. \p outermost is the line of the bar at the edge
  //! of the frame.
  EdgeMetrics MeasureEdge(const LineSpec& bar,
                          const LineSpec& picture,
                          const LineSpec& outermost,
                          unsigned int thickness,
                          bool boxed);

  LineSpec Row(unsigned int y, unsigned int x0, unsigned int x1) const { return {true, y, x0, x1}; }
  LineSpec Column(unsigned int x, unsigned int y0, unsigned int y1) const
  {
    return {false, x, y0, y1};
  }

  //! \brief Fold one classified bar line into the running quality figures.
  void Accumulate(const LineOutcome& outcome);

  float EdgeScore(const EdgeMetrics& edge) const;

  //! \brief Fold the accumulated evidence and the four edges into a confidence. Evidence about
  //! the rect, never a correction to it.
  float Score(const std::array<EdgeMetrics, 4>& edges) const;

  /*!
   * \brief Walk lines inward from one edge until the first picture line, accumulating the bar
   * lines. \p step is +1 walking up from \p from, -1 walking down.
   * \return where the walk rested, which is the content boundary on that edge
   */
  template<typename TLine>
  unsigned int Walk(unsigned int from, unsigned int limit, int step, const TLine& line)
  {
    unsigned int edge = from;
    while (step > 0 ? edge < limit : edge > limit)
    {
      const LineOutcome outcome = Classify(line(step > 0 ? edge : edge - 1));
      if (outcome.classification == LineClass::Picture)
        break;
      Accumulate(outcome);
      edge = step > 0 ? edge + 1 : edge - 1;
    }
    return edge;
  }

  const FrameRef& m_frame;
  const DetectorParams& m_params;

  CRectInt m_roi;
  unsigned int m_shift{0};
  unsigned int m_bytes{1};
  unsigned int m_threshold{0}; //!< 8-bit equivalent bar threshold
  unsigned int m_fullScale{219}; //!< 8-bit equivalent nominal signal excursion
  unsigned int m_chromaShiftX{1};
  unsigned int m_chromaShiftY{1};
  bool m_hasChroma{false};
  bool m_rangeAssumed{false};

  CHistogram m_histogram;
  CHistogram m_remainder;
  CHistogram m_chromaU;
  CHistogram m_chromaV;

  unsigned int m_barLines{0};
  CHistogram m_lineHighs;
  CHistogram m_lineSpreads;
};

template<typename T>
CDetector<T>::CDetector(const FrameRef& frame, const DetectorParams& params)
  : m_frame(frame),
    m_params(params)
{
  m_shift = frame.bitDepth > 8 ? frame.bitDepth - 8 : 0;
  m_bytes = sizeof(T);

  ColorRange range = frame.range;
  if (range == ColorRange::Unspecified)
  {
    range = ColorRange::Limited;
    m_rangeAssumed = true;
  }

  const unsigned int black = range == ColorRange::Full ? 0u : 16u;
  m_threshold = black + m_params.margin;
  m_fullScale = range == ColorRange::Full ? 255u : 219u;

  m_chromaShiftX = frame.subsampling == ChromaSubsampling::YUV444 ? 0u : 1u;
  m_chromaShiftY = frame.subsampling == ChromaSubsampling::YUV420 ? 1u : 0u;
  m_hasChroma = frame.u.data != nullptr && frame.v.data != nullptr;
}

template<typename T>
CSampleLine<T> CDetector<T>::Luma(const LineSpec& line) const
{
  const std::ptrdiff_t stride = m_frame.y.strideBytes;
  const std::ptrdiff_t bytes = static_cast<std::ptrdiff_t>(m_bytes);

  if (line.row)
  {
    return {m_frame.y, m_shift,
            static_cast<std::ptrdiff_t>(line.index) * stride +
                static_cast<std::ptrdiff_t>(line.begin) * bytes,
            bytes, line.end - line.begin};
  }
  return {m_frame.y, m_shift,
          static_cast<std::ptrdiff_t>(line.begin) * stride +
              static_cast<std::ptrdiff_t>(line.index) * bytes,
          stride, line.end - line.begin};
}

template<typename T>
CSampleLine<T> CDetector<T>::Chroma(const PlaneRef& plane, const LineSpec& line) const
{
  const std::ptrdiff_t stride = plane.strideBytes;
  const std::ptrdiff_t bytes = static_cast<std::ptrdiff_t>(m_bytes);

  if (line.row)
  {
    const unsigned int cy = line.index >> m_chromaShiftY;
    const unsigned int begin = line.begin >> m_chromaShiftX;
    const unsigned int end = (line.end + (1u << m_chromaShiftX) - 1) >> m_chromaShiftX;
    return {plane, m_shift,
            static_cast<std::ptrdiff_t>(cy) * stride + static_cast<std::ptrdiff_t>(begin) * bytes,
            bytes, end > begin ? end - begin : 0};
  }

  const unsigned int cx = line.index >> m_chromaShiftX;
  const unsigned int begin = line.begin >> m_chromaShiftY;
  const unsigned int end = (line.end + (1u << m_chromaShiftY) - 1) >> m_chromaShiftY;
  return {plane, m_shift,
          static_cast<std::ptrdiff_t>(begin) * stride + static_cast<std::ptrdiff_t>(cx) * bytes,
          stride, end > begin ? end - begin : 0};
}

//! \brief Whether the median chroma of this line is achromatic.
template<typename T>
bool CDetector<T>::ChromaIsNeutral(const LineSpec& line)
{
  if (!m_hasChroma)
    return true;

  const CSampleLine<T> u = Chroma(m_frame.u, line);
  const CSampleLine<T> v = Chroma(m_frame.v, line);
  if (u.Count() == 0)
    return true;

  m_chromaU.Reset();
  m_chromaV.Reset();
  for (unsigned int i = 0; i < u.Count(); ++i)
  {
    m_chromaU.Add(u[i]);
    m_chromaV.Add(v[i]);
  }

  const int neutral = 128;
  const int tolerance = static_cast<int>(m_params.chromaTolerance);
  const int medianU = static_cast<int>(m_chromaU.Percentile(0.5));
  const int medianV = static_cast<int>(m_chromaV.Percentile(0.5));

  return std::abs(medianU - neutral) <= tolerance && std::abs(medianV - neutral) <= tolerance;
}

template<typename T>
LineOutcome CDetector<T>::Classify(const LineSpec& line)
{
  LineOutcome outcome;

  const CSampleLine<T> luma = Luma(line);
  const unsigned int count = luma.Count();
  if (count == 0)
    return outcome;

  //! \brief The outermost above-threshold runs of minLength, and the wider span that also takes
  //! in clearly bright shorter runs close to them, such as the thin strokes of a logo.
  struct BrightRuns
  {
    //! \brief A range of samples, end exclusive.
    struct Span
    {
      unsigned int begin{0};
      unsigned int end{0};

      bool Empty() const { return begin == end; }
      unsigned int Extent() const { return end - begin; }
      void Append(const Span& other)
      {
        if (Empty())
          begin = other.begin;
        end = other.end;
      }
    };

    unsigned int minLength;
    unsigned int maxGap;
    unsigned int shortRunLevel; //!< a shorter run has to be brighter than this
    Span run{};
    unsigned int peak{0}; //!< brightest sample of the run
    Span outermost{}; //!< runs of minLength only
    Span joined{}; //!< with the shorter runs near them
    Span waiting{}; //!< shorter runs that a run of minLength may still follow

    void Extend(unsigned int at, unsigned int value)
    {
      if (run.Empty())
        run.begin = at;
      run.end = at + 1;
      peak = std::max(peak, value);
    }

    void Flush()
    {
      if (run.Empty())
        return;

      if (run.Extent() >= minLength)
      {
        if (!waiting.Empty() && run.begin - waiting.end <= maxGap)
          joined.Append(waiting);
        waiting = {};
        joined.Append(run);
        outermost.Append(run);
      }
      else if (peak > shortRunLevel)
      {
        if (!joined.Empty() && run.begin - joined.end <= maxGap)
        {
          joined.Append(run);
        }
        else
        {
          if (!waiting.Empty() && run.begin - waiting.end > maxGap)
            waiting = {};
          waiting.Append(run);
        }
      }
      run = {};
      peak = 0;
    }
  };

  m_histogram.Reset();
  BrightRuns runs{m_params.minRunLength, m_params.maxRunGap, m_threshold + m_params.margin};

  for (unsigned int i = 0; i < count; ++i)
  {
    const unsigned int value = luma[i];
    m_histogram.Add(value);

    if (value > m_threshold)
      runs.Extend(i, value);
    else
      runs.Flush();
  }
  runs.Flush();

  const LineStats stats = RobustStats(m_histogram);

  outcome.high = stats.high;
  outcome.spread = stats.spread;

  std::optional<bool> neutral;
  const auto chromaIsNeutral = [this, &neutral, &line]()
  {
    if (!neutral)
      neutral = ChromaIsNeutral(line);
    return *neutral;
  };

  if (stats.high <= m_threshold && stats.spread <= m_params.flatBand && chromaIsNeutral())
  {
    outcome.classification = LineClass::Bar;
    return outcome;
  }

  if (runs.outermost.Empty())
    return outcome; // nothing bright enough to be an overlay

  // Grain and small lights in real picture join as well, but over more of the line than a logo.
  const bool logoSized = static_cast<float>(runs.joined.Extent()) <=
                         m_params.maxJoinedExtent * static_cast<float>(count);
  const auto& overlay = logoSized ? runs.joined : runs.outermost;

  const unsigned int extent = overlay.Extent();
  if (static_cast<float>(extent) >= m_params.overlaySuspectExtent * static_cast<float>(count))
    return outcome;

  m_remainder.Reset();
  for (unsigned int i = 0; i < count; ++i)
  {
    if (i < overlay.begin || i >= overlay.end)
      m_remainder.Add(luma[i]);
  }

  if (m_remainder.Total() == 0)
    return outcome;

  const LineStats remainder = RobustStats(m_remainder);

  if (remainder.high > m_threshold || remainder.spread > m_params.flatBand || !chromaIsNeutral())
    return outcome;

  outcome.high = remainder.high;
  outcome.spread = remainder.spread;

  // Subtitles, logos and burn-ins are horizontally localised where real picture is not.
  if (static_cast<float>(extent) < m_params.overlayMaxExtent * static_cast<float>(count))
    outcome.classification = LineClass::Overlay;

  return outcome;
}

template<typename T>
void CDetector<T>::Accumulate(const LineOutcome& outcome)
{
  ++m_barLines;
  m_lineHighs.Add(outcome.high);
  m_lineSpreads.Add(outcome.spread);
}

//! \brief Measure the boundary between the last bar line and the first picture line.
template<typename T>
EdgeMetrics CDetector<T>::MeasureEdge(const LineSpec& bar,
                                      const LineSpec& picture,
                                      const LineSpec& outermost,
                                      unsigned int thickness,
                                      bool boxed)
{
  EdgeMetrics metrics;
  metrics.thickness = thickness;
  if (thickness == 0)
    return metrics;

  const CSampleLine<T> barLine = Luma(bar);
  const CSampleLine<T> pictureLine = Luma(picture);
  const CSampleLine<T> outerLine = Luma(outermost);
  const unsigned int count = std::min({barLine.Count(), pictureLine.Count(), outerLine.Count()});
  if (count == 0)
    return metrics;

  unsigned int stepped = 0;
  unsigned int compared = 0;
  unsigned int reaching = 0;
  const auto compare = [&](bool skipOverlay)
  {
    m_histogram.Reset();
    m_remainder.Reset();
    stepped = compared = reaching = 0;
    for (unsigned int i = 0; i < count; ++i)
    {
      const unsigned int barValue = barLine[i];
      const unsigned int pictureValue = pictureLine[i];
      if (skipOverlay && barValue > m_threshold)
      {
        if (outerLine[i] > m_threshold)
          ++reaching;
        continue;
      }

      ++compared;
      m_histogram.Add(barValue);
      m_remainder.Add(pictureValue);
      if (pictureValue > barValue + m_params.margin)
        ++stepped;
    }
  };

  const auto measure = [&]
  {
    const int barCeiling = static_cast<int>(m_histogram.Percentile(0.995));
    const int pictureLevel = static_cast<int>(m_remainder.Percentile(0.9));
    const int step = pictureLevel - barCeiling;

    EdgeMetrics measured;
    measured.thickness = thickness;
    measured.measured = true;
    measured.step = step > 0 ? static_cast<float>(step) / static_cast<float>(m_fullScale) : 0.0f;
    measured.coverage = static_cast<float>(stepped) / static_cast<float>(compared);
    return measured;
  };

  compare(false);
  metrics = measure();

  // A logo lying across the boundary says nothing about it, and leaves the rest of it sharp. Text
  // on black does not, and has bars on both axes. More than a logo spans is no logo, and neither
  // is what reaches the edge of the frame, as a ticker does.
  if (!boxed)
  {
    compare(true);
    const bool logoSized = static_cast<float>(count - compared) <=
                           m_params.maxJoinedExtent * static_cast<float>(count);
    if (logoSized && reaching < m_params.minRunLength && stepped * 2 > compared)
    {
      const EdgeMetrics rest = measure();
      if (EdgeScore(rest) > EdgeScore(metrics))
        metrics = rest;
    }
  }
  return metrics;
}

template<typename T>
DetectionResult CDetector<T>::Run()
{
  DetectionResult result;

  m_roi = m_frame.roi;
  if (m_roi.IsEmpty())
    m_roi = CRectInt(0, 0, static_cast<int>(m_frame.width), static_cast<int>(m_frame.height));

  m_roi.x1 = std::max(0, m_roi.x1);
  m_roi.y1 = std::max(0, m_roi.y1);
  m_roi.x2 = std::min(static_cast<int>(m_frame.width), m_roi.x2);
  m_roi.y2 = std::min(static_cast<int>(m_frame.height), m_roi.y2);

  result.rect = m_roi;

  if (m_frame.y.data == nullptr || m_roi.Width() <= 0 || m_roi.Height() <= 0)
  {
    result.degenerate = true;
    return result;
  }

  const unsigned int x0 = static_cast<unsigned int>(m_roi.x1);
  const unsigned int x1 = static_cast<unsigned int>(m_roi.x2);
  const unsigned int y0 = static_cast<unsigned int>(m_roi.y1);
  const unsigned int y1 = static_cast<unsigned int>(m_roi.y2);

  //! \brief What survived the walks is too little to be content.
  const auto noContent = [this](unsigned int low, unsigned int high)
  { return high <= low || high - low < m_params.minContentExtent; };

  const auto row = [&](unsigned int y) { return Row(y, x0, x1); };
  unsigned int top = Walk(y0, y1, 1, row);
  unsigned int bottom = Walk(y1, top, -1, row);

  if (noContent(top, bottom))
  {
    result.degenerate = true;
    return result;
  }

  // A finding thinner than the floor is not a bar.
  const auto discardSubFloor = [&](unsigned int& edge, unsigned int limit, bool low)
  {
    const unsigned int thickness = low ? edge - limit : limit - edge;
    if (thickness == 0 || thickness >= m_params.edgeThicknessFloor)
      return;
    edge = limit;
  };
  discardSubFloor(top, y0, true);
  discardSubFloor(bottom, y1, false);

  const auto column = [&](unsigned int x) { return Column(x, top, bottom); };
  unsigned int left = Walk(x0, x1, 1, column);
  unsigned int right = Walk(x1, left, -1, column);

  if (noContent(left, right))
  {
    result.degenerate = true;
    return result;
  }

  discardSubFloor(left, x0, true);
  discardSubFloor(right, x1, false);

  result.rect = CRectInt(static_cast<int>(left), static_cast<int>(top), static_cast<int>(right),
                         static_cast<int>(bottom));

  const unsigned int topBar = top - y0;
  const unsigned int bottomBar = y1 - bottom;
  const unsigned int leftBar = left - x0;
  const unsigned int rightBar = x1 - right;

  const bool boxed = topBar + bottomBar > 0 && leftBar + rightBar > 0;

  // Top, bottom, left, right.
  const std::array<EdgeMetrics, 4> edges{
      MeasureEdge(Row(top - 1, left, right), Row(top, left, right), Row(y0, left, right), topBar,
                  boxed),
      MeasureEdge(Row(bottom, left, right), Row(bottom - 1, left, right), Row(y1 - 1, left, right),
                  bottomBar, boxed),
      MeasureEdge(Column(left - 1, top, bottom), Column(left, top, bottom), Column(x0, top, bottom),
                  leftBar, boxed),
      MeasureEdge(Column(right, top, bottom), Column(right - 1, top, bottom),
                  Column(x1 - 1, top, bottom), rightBar, boxed)};

  result.confidence = Score(edges);
  return result;
}

template<typename T>
float CDetector<T>::EdgeScore(const EdgeMetrics& edge) const
{
  return std::clamp(edge.step / m_params.edgeStepReference, 0.0f, 1.0f) * edge.coverage;
}

template<typename T>
float CDetector<T>::Score(const std::array<EdgeMetrics, 4>& edges) const
{
  const float margin = static_cast<float>(m_params.margin);
  const float band = static_cast<float>(m_params.flatBand);

  // Threshold headroom and dispersion headroom on the worst bar line.
  float separation = 1.0f;
  float flatness = 1.0f;
  if (m_barLines > 0)
  {
    const float highs = static_cast<float>(m_lineHighs.Percentile(0.9));
    const float spreads = static_cast<float>(m_lineSpreads.Percentile(0.9));
    separation = std::clamp((static_cast<float>(m_threshold) - highs) / margin, 0.0f, 1.0f);
    // Full marks until half the permitted dispersion is used.
    flatness = std::clamp((band - spreads) / (band * 0.5f), 0.0f, 1.0f);
  }

  // Costs confidence, never moves an edge.
  const auto asymmetry = [this](unsigned int a, unsigned int b)
  {
    const unsigned int reference = std::max({a, b, m_params.edgeThicknessFloor});
    const unsigned int difference = a > b ? a - b : b - a;
    return std::clamp(static_cast<float>(difference) / static_cast<float>(reference), 0.0f, 1.0f);
  };
  const float worstAsymmetry = std::max(asymmetry(edges[0].thickness, edges[1].thickness),
                                        asymmetry(edges[2].thickness, edges[3].thickness));
  const float symmetry = 1.0f - m_params.symmetryPenalty * worstAsymmetry;

  float confidence = 1.0f;
  bool haveEvidence = false;
  if (m_barLines > 0)
  {
    confidence = std::min(separation, flatness);
    haveEvidence = true;
  }
  for (const EdgeMetrics& edge : edges)
  {
    if (!edge.measured)
      continue;
    confidence = haveEvidence ? std::min(confidence, EdgeScore(edge)) : EdgeScore(edge);
    haveEvidence = true;
  }

  confidence *= symmetry;
  if (m_rangeAssumed)
    confidence *= m_params.rangeAssumedPenalty;
  if (!m_hasChroma)
    confidence *= m_params.chromaAbsentPenalty;

  return std::clamp(confidence, 0.0f, 1.0f);
}

} // unnamed namespace

DetectionResult DetectContentRect(const FrameRef& frame, const DetectorParams& params)
{
  if (frame.width == 0 || frame.height == 0 || frame.bitDepth < 8 || frame.bitDepth > 16)
  {
    DetectionResult rejected;
    rejected.degenerate = true;
    return rejected;
  }

  if (frame.bitDepth == 8)
    return CDetector<uint8_t>(frame, params).Run();

  return CDetector<uint16_t>(frame, params).Run();
}

} // namespace KODI::VIDEO::GEOMETRY
