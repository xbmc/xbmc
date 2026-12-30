/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugCoreUsage.h"

#include "DebugFrameTime.h"
#include "DebugVerdict.h"
#include "ServiceBroker.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/TextureFormats.h"
#include "utils/CPUInfo.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <utility>

#if defined(TARGET_POSIX)
#include <unistd.h>
#endif

namespace
{
constexpr auto SAMPLE_INTERVAL = std::chrono::seconds(1);
// Longer gaps mean the overlay was hidden, so the history would have a hole
constexpr auto MAX_SAMPLE_GAP = std::chrono::seconds(3);
// A third of a second after the Threads line, see DebugThreadUsage.cpp
constexpr auto SAMPLE_PHASE = std::chrono::milliseconds(333);
// CCPUInfo repeats its last values within half a second, and the draw thread may be busy for a while
constexpr auto MIN_SAMPLE_DISTANCE = std::chrono::milliseconds(750);

constexpr uint32_t COLOR_TRACK = CDebugCanvas::COLOR_TRACK;
constexpr uint32_t COLOR_TEXT = CDebugCanvas::COLOR_TEXT;
constexpr uint32_t COLOR_LOW = CDebugCanvas::COLOR_LOW;
constexpr uint32_t COLOR_MEDIUM = CDebugCanvas::COLOR_MEDIUM;
constexpr uint32_t COLOR_HIGH = CDebugCanvas::COLOR_HIGH;
constexpr uint32_t COLOR_SEPARATOR = 0x5AFFFFFF;
constexpr uint32_t COLOR_CLOCK = 0xFFFFFFFF;
constexpr uint32_t COLOR_LABEL = 0x8C000000; //!< behind a text on a curve
constexpr uint32_t COLOR_KODI = 0xFFA78BFA;
constexpr uint32_t COLOR_KODI_TEXT = 0xFF1B1033; //!< on COLOR_KODI
constexpr uint32_t COLOR_OTHER = 0xFF76828C;
constexpr std::array<uint32_t, 4> CORE_COLORS = {0xFF3DDC84, 0xFF3F8CFF, 0xFFFFB547, 0xFFFF6AD5};

// Sizes for a 1080 pixel high screen
constexpr float PADDING = CDebugCanvas::PADDING;
constexpr float TEXT_HEIGHT = CDebugCanvas::TEXT_HEIGHT;
constexpr float GAP = CDebugCanvas::GAP;
// In bars mode
constexpr float BAR_GAP = 10.0f;
constexpr float BAR_HEIGHT = 110.0f;
constexpr float TOTAL_GAP = 20.0f; //!< between the last core's bar and the total's
constexpr float BAR_LABEL_GAP = 4.0f; //!< above a text below a bar
// In history mode
constexpr float ROW_HEIGHT = 27.0f;
constexpr float ROW_GAP = 3.0f;
constexpr float MEMORY_HEIGHT = 48.0f;
constexpr float LATE_WIDTH = 2.0f; //!< of the mark for late frames
constexpr float LATE_HEIGHT = 4.0f;

uint32_t UsageColor(float percent)
{
  if (percent >= 90.0f)
    return COLOR_HIGH;
  return percent >= 70.0f ? COLOR_MEDIUM : COLOR_LOW;
}

//! The clock from a cpufreq file in GHz, 0 if it can't be read
float ReadClock(int core, std::string_view file)
{
  std::ifstream stream(StringUtils::Format("/sys/devices/system/cpu/cpu{}/cpufreq/{}", core, file));
  float kHz = 0.0f;
  stream >> kHz;
  return stream ? kHz / 1e6f : 0.0f;
}

template<class T>
void AddSample(std::vector<T>& samples, const T& sample)
{
  samples.push_back(sample);
  if (samples.size() > DebugTimeAxis::MAX_SECONDS)
    samples.erase(samples.begin());
}
} // namespace

CDebugCoreUsage::CDebugCoreUsage(CDebugDrawThread& drawThread) : m_drawThread(drawThread)
{
}

CDebugCoreUsage::~CDebugCoreUsage()
{
  m_readJob.Wait();
  m_job.Wait();
}

void CDebugCoreUsage::Update(Graph graph, bool memory, int lateFrames, int thermalStatus)
{
  const auto cpuInfo = CServiceBroker::GetCPUInfo();
  if (!cpuInfo || !cpuInfo->SupportsCoreUsage())
    return;

  const auto now = std::chrono::steady_clock::now();
  if (now - m_lastUpdate > MAX_SAMPLE_GAP)
  {
    // Also drop a reading from before the overlay was hidden
    m_history.clear();
    m_memory.clear();
    m_late.clear();
    m_heat.clear();
    m_lateFrames = lateFrames;
    m_outdated = m_readJob.Busy();
    m_readJob.TakeDone();
    m_nextSample = now;
  }
  m_lastUpdate = now;

  if (m_readJob.TakeDone() && !std::exchange(m_outdated, false) && !m_readCores.empty())
  {
    m_total = m_readTotal;
    // By id, as cores can go offline and come back
    std::vector<Core> history;
    for (Core& read : m_readCores)
    {
      const auto known = std::ranges::find(m_history, read.id, &Core::id);
      Core& core = history.emplace_back(known != m_history.end() ? std::move(*known)
                                                                 : Core{read.id, 0.0f, {}});
      core.maxClock = std::max({core.maxClock, read.maxClock, read.samples.front().clock});
      AddSample(core.samples, read.samples.front());
    }
    m_history = std::move(history);
    if (m_readMemory)
      AddSample(m_memory, *m_readMemory);
    // The counter starts over after a break
    AddSample(m_late, std::max(0, lateFrames - m_lateFrames));
    m_lateFrames = lateFrames;
    if (thermalStatus >= 0)
      AddSample(m_heat, thermalStatus);
    m_changed = true;
  }
  if (!memory)
    m_memory.clear();

  if (now < m_nextSample || m_readJob.Busy())
    return;

  if (m_history.empty())
  {
    m_nextSample = now + SAMPLE_INTERVAL;
  }
  else
  {
    m_nextSample =
        now - (now.time_since_epoch() - SAMPLE_PHASE) % SAMPLE_INTERVAL + SAMPLE_INTERVAL;
    if (m_nextSample - now < MIN_SAMPLE_DISTANCE)
      m_nextSample += SAMPLE_INTERVAL;
  }
  m_readJob.Start(m_drawThread,
                  [this, clocks = graph != Graph::OFF, memory] { Read(clocks, memory); });
}

void CDebugCoreUsage::Read(bool clocks, bool memory)
{
  if (!m_cpuInfo)
    m_cpuInfo = CCPUInfo::GetCPUInfo();

  const auto now = std::chrono::steady_clock::now();
  const auto elapsed = now - m_lastRead;
  m_lastRead = now;

  m_readTotal = m_cpuInfo->GetUsedPercentage();
  m_readCores.clear();
  m_readMemory.reset();
  // A reading covers the time since the one before, which may have waited for the draw thread
  if (elapsed < MIN_SAMPLE_DISTANCE || elapsed > MAX_SAMPLE_GAP)
    return;

  // Not GetCPUCount(), which on Windows only counts the current processor group
  for (const auto& core : m_cpuInfo->GetCores())
  {
    Core& read = m_readCores.emplace_back(Core{core.m_id, 0.0f, {}});
    read.samples.push_back({static_cast<float>(core.m_usagePercent), 0.0f});
#if defined(TARGET_POSIX)
    if (clocks)
    {
      read.samples.front().clock = ReadClock(core.m_id, "scaling_cur_freq");
      read.maxClock = ReadClock(core.m_id, "cpuinfo_max_freq");
    }
#endif
  }

#if defined(TARGET_POSIX)
  if (!memory)
    return;

  uint64_t pages = 0;
  uint64_t residentPages = 0;
  std::ifstream("/proc/self/statm") >> pages >> residentPages;
  uint64_t totalKB = 0;
  std::optional<uint64_t> availableKB; // can be 0
  std::ifstream meminfo("/proc/meminfo");
  for (std::string line; (totalKB == 0 || !availableKB) && std::getline(meminfo, line);)
  {
    if (line.starts_with("MemTotal:"))
      totalKB = std::strtoull(line.c_str() + 9, nullptr, 10);
    else if (line.starts_with("MemAvailable:"))
      availableKB = std::strtoull(line.c_str() + 13, nullptr, 10);
  }
  if (totalKB == 0 || !availableKB)
    return;

  constexpr float GB_IN_KB = 1024.0f * 1024.0f;
  const float total = static_cast<float>(totalKB) / GB_IN_KB;
  const float free = std::min(static_cast<float>(*availableKB) / GB_IN_KB, total);
  // Kodi's files in memory also count as available
  const float kodi = std::min(
      static_cast<float>(residentPages * sysconf(_SC_PAGESIZE) / 1024) / GB_IN_KB, total - free);
  m_readMemory = Memory{kodi, total - free - kodi, free};
#endif
}

bool CDebugCoreUsage::HasClocks(const std::vector<Core>& cores)
{
  return std::ranges::any_of(cores, [](const Core& core) { return core.maxClock > 0.0f; });
}

std::string CDebugCoreUsage::GetSummary() const
{
  if (m_history.empty())
    return {};

  std::string summary;
  for (const Core& core : m_history)
  {
    summary += StringUtils::Format("#{} {:.0f}%  ", core.id,
                                   static_cast<double>(core.samples.back().usage));
  }
  return summary + StringUtils::Format("(total {}%)", m_total);
}

CSize CDebugCoreUsage::Prepare(const CRect& view,
                               Graph graph,
                               float scale,
                               const DebugTimeAxis& axis)
{
  m_scale = 0.0f;
  m_redrew = false;
  m_drawTime = {};
  m_drawCpu = {};
  if (graph == Graph::OFF || m_history.empty() || view.IsEmpty())
    return {};

  const float cores = static_cast<float>(m_history.size());
  const bool memory = !m_memory.empty();
  // The bars' width, or 0 for the history, whose plot has a fixed width in pixels
  float width = 0.0f;
  float height = 0.0f;
  if (graph == Graph::BARS)
  {
    width = 2 * PADDING + (cores + 1) * CDebugCanvas::BAR_WIDTH + (cores - 1) * BAR_GAP +
            TOTAL_GAP + (memory ? TOTAL_GAP + CDebugCanvas::BAR_WIDTH : 0.0f);
    height = 2 * PADDING + (TEXT_HEIGHT + GAP) + BAR_HEIGHT + BAR_LABEL_GAP + TEXT_HEIGHT +
             (HasClocks(m_history) ? BAR_LABEL_GAP + TEXT_HEIGHT : 0.0f);
    scale = std::min(scale, (view.Width() - 2 * CDebugCanvas::MARGIN) / width);
  }
  else
  {
    height = 2 * PADDING + cores * ROW_HEIGHT + (cores - 1) * ROW_GAP +
             (memory ? ROW_GAP + MEMORY_HEIGHT : 0.0f) +
             (m_heat.empty() ? 0.0f : ROW_GAP + TEXT_HEIGHT);
  }
  // Shrink the graphic if it would not fit on the screen with many cores
  scale = std::min(scale, (view.Height() - 2 * CDebugCanvas::MARGIN) / height);
  if (scale <= 0.0f)
    return {};
  const auto w = static_cast<unsigned int>(width > 0.0f ? std::lround(width * scale)
                                                        : CDebugCanvas::Width(scale, axis));
  const auto h = static_cast<unsigned int>(std::lround(height * scale));
  m_changed = m_changed || axis != m_drawAxis;

  // A finished drawing goes to the texture that isn't shown, unless the size changed since
  if (m_job.TakeDone() && m_drawWidth == m_width && m_drawHeight == m_height && m_textures[0])
  {
    m_front = (m_front + 1) % m_textures.size();
    m_textures[m_front]->Update(m_width, m_height, m_width * 4, XB_FMT_A8R8G8B8,
                                reinterpret_cast<const unsigned char*>(m_pixels.data()), false);
    m_uploaded = true;
    m_redrew = true;
    m_drawTime = m_job.Time();
    m_drawCpu = m_job.CpuTime();
  }

  // The textures and pixels are only replaced while no drawing runs
  if ((w != m_width || h != m_height || !m_textures[0]) && !m_job.Busy())
  {
    m_width = w;
    m_height = h;
    m_uploaded = false;
    for (auto& texture : m_textures)
    {
      texture = CTexture::CreateTexture(w, h, XB_FMT_A8R8G8B8);
      if (!texture)
      {
        m_textures = {};
        return {};
      }
    }
    m_front = 0;
    m_changed = true;
  }
  if (!m_textures[m_front])
    return {};

  if ((m_changed || graph != m_drawnGraph) && !m_job.Busy() && w == m_width && h == m_height)
  {
    m_drawHistory = m_history;
    m_drawMemory = m_memory;
    m_drawLate = m_late;
    m_drawHeat = m_heat;
    m_drawTotal = m_total;
    m_drawAxis = axis;
    m_drawWidth = w;
    m_drawHeight = h;
    m_job.Start(m_drawThread, [this, graph, scale] { Draw(graph, scale); });
    m_changed = false;
    m_drawnGraph = graph;
  }

  m_scale = scale;
  return {static_cast<float>(w), static_cast<float>(h)};
}

void CDebugCoreUsage::RenderAt(const CPoint& position) const
{
  const auto& texture = m_textures[m_front];
  if (m_scale <= 0.0f || !texture || !m_uploaded)
    return;

  const CRect rect(position.x, position.y, position.x + static_cast<float>(m_width),
                   position.y + static_cast<float>(m_height));
  // The texture may be padded, e.g. to a power of two
  const CRect texCoords(
      0.0f, 0.0f, static_cast<float>(m_width) / static_cast<float>(texture->GetTextureWidth()),
      static_cast<float>(m_height) / static_cast<float>(texture->GetTextureHeight()));
  CGUITexture::DrawQuad(rect, 0xFFFFFFFF, texture.get(), &texCoords, -1.0f);
}

void CDebugCoreUsage::Reset()
{
  m_readJob.Wait();
  m_readJob.TakeDone();
  m_outdated = false;
  m_cpuInfo.reset();
  m_lastRead = {};
  m_lastUpdate = {};
  m_history = {};
  m_memory = {};
  m_late = {};
  m_heat = {};
  m_lateFrames = 0;
  m_job.Wait();
  m_job.TakeDone();
  m_pixels = std::vector<uint32_t>();
  m_textures = {};
  m_front = 0;
  m_uploaded = false;
  m_scale = 0.0f;
  m_width = 0;
  m_height = 0;
}

void CDebugCoreUsage::Draw(Graph graph, float scale)
{
  CDebugCanvas canvas(m_pixels, m_drawWidth, m_drawHeight, scale);
  if (graph == Graph::BARS)
    DrawBars(canvas);
  else
    DrawHistory(canvas);
}

void CDebugCoreUsage::DrawMemoryBar(CDebugCanvas& canvas, int x, int top, int bottom) const
{
  const Memory& now = m_drawMemory.back();
  const float all = now.kodi + now.other + now.free;
  const auto toY = [&](float size)
  { return bottom - static_cast<int>(std::lround((bottom - top) * size / all)); };
  const int right = x + canvas.Px(CDebugCanvas::BAR_WIDTH);
  const int kodiTop = toY(now.kodi);
  const int otherTop = toY(now.kodi + now.other);
  canvas.Fill(x, top, right, bottom, COLOR_TRACK);
  canvas.Fill(x, kodiTop, right, bottom, COLOR_KODI);
  canvas.Fill(x, otherTop, right, kodiTop, COLOR_OTHER);

  // Each value in the middle of its part, moved up or down where one is too small for it
  const int gap = canvas.Px(GAP);
  const int textHeight = canvas.TextHeight();
  const int step = textHeight + gap;
  const auto middle = [&](int from, int to) { return (from + to - textHeight) / 2; };
  int kodiY = std::min(middle(kodiTop, bottom), bottom - step);
  int otherY = std::min(middle(otherTop, kodiTop), kodiY - step);
  const int freeY = std::max(std::min(middle(top, otherTop), otherY - step), top + gap);
  otherY = std::max(otherY, freeY + step);
  kodiY = std::max(kodiY, otherY + step);

  const auto value = [&](float size, int y, int from, int to, uint32_t color, uint32_t outside)
  {
    const std::string str =
        size < 0.095f
            ? StringUtils::Format("{:.0f}M", static_cast<double>(size) * 1024)
            : StringUtils::Format("{:.{}f}", static_cast<double>(size), size < 99.95f ? 1 : 0);
    const bool inside = y >= from && y + textHeight <= to;
    if (!inside)
    {
      const int half = canvas.TextWidth(str) / 2 + gap;
      canvas.Fill((x + right) / 2 - half, y - gap / 2, (x + right) / 2 + half,
                  y + textHeight + gap / 2, CDebugCanvas::COLOR_BACKDROP);
    }
    canvas.TextCentered(x, right, y, str, inside ? color : outside);
  };
  // Orange from twice the free memory the verdict warns at
  const float low = CDebugVerdict::LowMemory(all);
  const uint32_t freeColor = now.free < low       ? COLOR_HIGH
                             : now.free < 2 * low ? COLOR_MEDIUM
                                                  : COLOR_TEXT;
  value(now.kodi, kodiY, kodiTop, bottom, COLOR_KODI_TEXT, COLOR_KODI);
  value(now.other, otherY, otherTop, kodiTop, COLOR_CLOCK, COLOR_TEXT);
  value(now.free, freeY, top, otherTop, freeColor, freeColor);
}

void CDebugCoreUsage::DrawBars(CDebugCanvas& canvas) const
{
  constexpr float BAR_WIDTH = CDebugCanvas::BAR_WIDTH;
  const auto px = [&canvas](float value) { return canvas.Px(value); };
  const int padding = px(PADDING);
  const int gap = px(GAP);
  const int textHeight = canvas.TextHeight();
  const int barTop = padding + textHeight + gap;
  const int barBottom = barTop + px(BAR_HEIGHT);
  const int labelY = barBottom + px(BAR_LABEL_GAP);
  const float total = std::clamp(static_cast<float>(m_drawTotal), 0.0f, 100.0f);
  const auto toY = [&](float usage)
  { return barBottom - static_cast<int>(std::lround((barBottom - barTop) * usage / 100)); };

  for (size_t core = 0; core < m_drawHistory.size(); ++core)
  {
    const Core& data = m_drawHistory[core];
    const float usage = std::clamp(data.samples.back().usage, 0.0f, 100.0f);
    // Rounded from the absolute position, so the error does not add up over many cores
    const float barLeft = PADDING + static_cast<float>(core) * (BAR_WIDTH + BAR_GAP);
    const int x = px(barLeft);
    const int right = px(barLeft + BAR_WIDTH);
    const int top = toY(usage);
    canvas.Fill(x, barTop, right, barBottom, COLOR_TRACK);
    canvas.Fill(x, top, right, barBottom, UsageColor(usage));

    const std::string value = StringUtils::Format("{:.0f}%", static_cast<double>(usage));
    const int valueY = std::max(top - textHeight - gap, padding);
    const float clock = data.samples.back().clock;
    if (clock > 0.0f)
    {
      const int mark =
          barBottom - static_cast<int>(std::lround((barBottom - barTop) * clock / data.maxClock));
      canvas.Fill(x - gap, mark, right + gap, mark + canvas.Thickness(2.0f), COLOR_CLOCK);
      canvas.TextCentered(x, right, labelY + textHeight + px(BAR_LABEL_GAP),
                          StringUtils::Format("{:.1f}", static_cast<double>(clock)),
                          CDebugCanvas::COLOR_UNIT);
      // The mark can be behind the value
      const int half = canvas.TextWidth(value) / 2 + gap;
      canvas.Fill((x + right) / 2 - half, valueY - gap / 2, (x + right) / 2 + half,
                  valueY + textHeight + gap / 2, COLOR_LABEL);
    }
    canvas.TextCentered(x, right, valueY, value);
    canvas.TextCentered(x, right, labelY, StringUtils::Format("#{}", data.id));
  }

  // The average of all cores across their bars, and the total in a bar of its own
  const float coresRight =
      PADDING + static_cast<float>(m_drawHistory.size()) * (BAR_WIDTH + BAR_GAP) - BAR_GAP;
  const int totalTop = toY(total);
  canvas.DashedLine(padding - px(3.0f), px(coresRight + 3.0f), totalTop);

  const int separator = px(coresRight + TOTAL_GAP / 2);
  canvas.Fill(separator, barTop, separator + canvas.Thickness(1.0f), barBottom, COLOR_SEPARATOR);

  const int x = px(coresRight + TOTAL_GAP);
  const int right = px(coresRight + TOTAL_GAP + BAR_WIDTH);
  canvas.Fill(x, barTop, right, barBottom, COLOR_TRACK);
  canvas.Fill(x, totalTop, right, barBottom, UsageColor(total));
  canvas.Outline(x, totalTop, right, barBottom);
  canvas.TextCentered(x, right, std::max(totalTop - textHeight - gap, padding),
                      StringUtils::Format("{:.0f}%", static_cast<double>(total)));
  canvas.TextCentered(x, right, labelY, "all");
  if (!m_drawMemory.empty())
  {
    const int memoryX = px(coresRight + 2 * TOTAL_GAP + BAR_WIDTH);
    DrawMemoryBar(canvas, memoryX, barTop, barBottom);
    canvas.TextCentered(memoryX, memoryX + px(BAR_WIDTH), labelY, "RAM");
  }
}

void CDebugCoreUsage::DrawHistory(CDebugCanvas& canvas) const
{
  const auto px = [&canvas](float value) { return canvas.Px(value); };
  const int padding = px(PADDING);
  const int gap = px(GAP);
  const int line = canvas.Thickness(1.0f);
  const int textHeight = canvas.TextHeight();
  const int plotX = 2 * padding + px(CDebugCanvas::LABEL_WIDTH);
  const int plotWidth = m_drawAxis.Width();
  const int labelRight = plotX - padding / 2;

  // A red mark at the bottom of the curves in each second with late frames
  const auto lateMarks = [&](int bottom)
  {
    const int width = canvas.Thickness(LATE_WIDTH);
    for (size_t i = m_drawAxis.First(m_drawLate.size()); i < m_drawLate.size(); ++i)
    {
      if (m_drawLate[i] == 0)
        continue;
      const int x =
          plotX + std::clamp(m_drawAxis.X(i, m_drawLate.size()) - width / 2, 0, plotWidth - width);
      canvas.Fill(x, bottom - px(LATE_HEIGHT), x + width, bottom, COLOR_HIGH);
    }
  };
  for (size_t core = 0; core < m_drawHistory.size(); ++core)
  {
    const Core& data = m_drawHistory[core];
    const auto& samples = data.samples;
    const uint32_t color = CORE_COLORS[core % CORE_COLORS.size()];
    const float rowTop = PADDING + static_cast<float>(core) * (ROW_HEIGHT + ROW_GAP);
    const int top = px(rowTop);
    const int bottom = px(rowTop + ROW_HEIGHT);
    const float clock = samples.back().clock;

    canvas.Fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);
    const std::string label = StringUtils::Format("#{}", data.id);
    if (clock > 0.0f)
    {
      canvas.TextRight(labelRight, (top + bottom) / 2 - textHeight - gap / 2, label);
      canvas.TextRight(labelRight, (top + bottom) / 2 + gap,
                       StringUtils::Format("{:.1f}", static_cast<double>(clock)),
                       CDebugCanvas::COLOR_UNIT);
    }
    else
      canvas.TextRight(labelRight, (top + bottom - textHeight) / 2, label);

    // The newest sample is at the right edge
    const auto toY = [&](float usage)
    {
      return bottom - line -
             static_cast<int>(
                 std::lround((bottom - top - line) * std::clamp(usage, 0.0f, 100.0f) / 100));
    };
    const int firstX = std::max(m_drawAxis.X(0, samples.size()), 0);
    int prevY = -1;
    for (int x = firstX; x < plotWidth; ++x)
    {
      const float position = std::max(m_drawAxis.Position(x, samples.size()), 0.0f);
      const auto index = std::min(static_cast<size_t>(position), samples.size() - 1);
      const float fraction = position - static_cast<float>(index);
      const float usage =
          index + 1 < samples.size()
              ? samples[index].usage + (samples[index + 1].usage - samples[index].usage) * fraction
              : samples[index].usage;
      const int y = toY(usage);
      canvas.Fill(plotX + x, y, plotX + x + 1, bottom, (color & 0x00FFFFFF) | 0x5A000000);
      const int fromY = prevY < 0 ? y : prevY;
      canvas.Fill(plotX + x, std::min(fromY, y), plotX + x + 1, std::max(fromY, y) + line, color);
      prevY = y;
    }

    // This core's average over the samples shown
    const size_t first = m_drawAxis.First(samples.size());
    float sum = 0.0f;
    for (size_t i = first; i < samples.size(); ++i)
      sum += samples[i].usage;
    canvas.DashedLine(plotX + firstX, plotX + plotWidth,
                      toY(sum / static_cast<float>(samples.size() - first)), color);

    lateMarks(bottom);

    // The clock in steps, with its maximum at the top
    prevY = -1;
    for (int x = firstX; x < plotWidth; ++x)
    {
      const float position = std::max(m_drawAxis.Position(x, samples.size()), 0.0f);
      const auto index = std::min(static_cast<size_t>(std::lround(position)), samples.size() - 1);
      if (samples[index].clock <= 0.0f)
      {
        prevY = -1;
        continue;
      }
      const int y = toY(100.0f * samples[index].clock / data.maxClock);
      const int fromY = prevY < 0 ? y : prevY;
      canvas.Fill(plotX + x, std::min(fromY, y), plotX + x + 1, std::max(fromY, y) + line,
                  COLOR_CLOCK);
      prevY = y;
    }

    // At the oldest samples, as it would hide the newest ones, and below a clock at its maximum
    const std::string value =
        StringUtils::Format("{:.0f}%", static_cast<double>(samples.back().usage));
    const int valueY = top + line + 2 * gap;
    canvas.Fill(plotX, valueY - gap, plotX + canvas.TextWidth(value) + 2 * gap,
                valueY + textHeight + gap, COLOR_LABEL);
    canvas.Text(plotX + gap, valueY, value);
  }

  // The total of all cores in a bar as high as all rows, made of one segment per core in its
  // colour, from #0 at the bottom. The total is the cores' average, so a core's segment is its
  // usage divided by the number of cores. The segments come from the same samples as the rows,
  // the label is the system's total.
  const int x = plotX + plotWidth + padding;
  const int right = x + px(CDebugCanvas::BAR_WIDTH);
  const int barTop = padding + textHeight + gap;
  const int barBottom =
      px(PADDING + static_cast<float>(m_drawHistory.size()) * (ROW_HEIGHT + ROW_GAP) - ROW_GAP);
  const auto toBarY = [&](float usage)
  { return barBottom - static_cast<int>(std::lround((barBottom - barTop) * usage / 100)); };
  canvas.Fill(x, barTop, right, barBottom, COLOR_TRACK);
  float stacked = 0.0f;
  for (size_t core = 0; core < m_drawHistory.size(); ++core)
  {
    const float share = std::clamp(m_drawHistory[core].samples.back().usage, 0.0f, 100.0f) /
                        static_cast<float>(m_drawHistory.size());
    // Rounded from the running sum, so the segments meet without gaps
    canvas.Fill(x, toBarY(std::min(stacked + share, 100.0f)), right, toBarY(stacked),
                CORE_COLORS[core % CORE_COLORS.size()]);
    stacked += share;
  }
  const int totalTop = toBarY(std::min(stacked, 100.0f));
  canvas.Outline(x, totalTop, right, barBottom);
  canvas.TextCentered(x, right, std::max(totalTop - textHeight - gap, padding),
                      StringUtils::Format("{}%", std::clamp(m_drawTotal, 0, 100)));

  // The temperature in the System line's colours
  if (!m_drawHeat.empty())
  {
    const int bottom = static_cast<int>(m_drawHeight) - padding;
    const int top = bottom - textHeight;
    canvas.TextRight(labelRight, top, "TMP");
    canvas.Fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);
    for (size_t i = m_drawAxis.First(m_drawHeat.size()); i < m_drawHeat.size(); ++i)
    {
      const int end = m_drawAxis.X(i, m_drawHeat.size()) + 1;
      canvas.Fill(plotX + std::max(end - m_drawAxis.pixels, 0), top, plotX + end, bottom,
                  m_drawHeat[i] == 0   ? COLOR_LOW
                  : m_drawHeat[i] <= 2 ? COLOR_MEDIUM
                                       : COLOR_HIGH);
    }
  }

  if (m_drawMemory.empty())
    return;

  // The memory, stacked like the bar beside it, which has the values
  const int top = barBottom + px(ROW_GAP);
  const int bottom = top + px(MEMORY_HEIGHT);
  canvas.TextRight(labelRight, (top + bottom - textHeight) / 2, "RAM");
  canvas.Fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);
  for (int column = std::max(m_drawAxis.X(0, m_drawMemory.size()), 0); column < plotWidth; ++column)
  {
    const float position = std::max(m_drawAxis.Position(column, m_drawMemory.size()), 0.0f);
    const auto index = std::min(static_cast<size_t>(position), m_drawMemory.size() - 1);
    const Memory& from = m_drawMemory[index];
    const Memory& to = m_drawMemory[std::min(index + 1, m_drawMemory.size() - 1)];
    const float fraction = position - static_cast<float>(index);
    const float all = from.kodi + from.other + from.free;
    const float kodi = std::lerp(from.kodi, to.kodi, fraction);
    const float used = std::lerp(from.kodi + from.other, to.kodi + to.other, fraction);
    const auto toMemoryY = [&](float size)
    { return bottom - static_cast<int>(std::lround((bottom - top) * size / all)); };
    canvas.Fill(plotX + column, toMemoryY(kodi), plotX + column + 1, bottom, COLOR_KODI);
    canvas.Fill(plotX + column, toMemoryY(used), plotX + column + 1, toMemoryY(kodi), COLOR_OTHER);
  }
  lateMarks(bottom);
  DrawMemoryBar(canvas, x, top, bottom);
}
