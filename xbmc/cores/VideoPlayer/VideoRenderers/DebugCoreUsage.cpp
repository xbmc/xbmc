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
constexpr size_t HISTORY_SAMPLES = 60;

constexpr uint32_t COLOR_BACKDROP = 0xAA000000;
constexpr uint32_t COLOR_TRACK = 0x26FFFFFF;
constexpr uint32_t COLOR_TEXT = 0xFFE6E6E6;
constexpr uint32_t COLOR_LOW = 0xFF3DDC84;
constexpr uint32_t COLOR_MEDIUM = 0xFFFFB547;
constexpr uint32_t COLOR_HIGH = 0xFFE5484D;
constexpr uint32_t COLOR_LINE = 0xE6FFFFFF;
constexpr uint32_t COLOR_SEPARATOR = 0x5AFFFFFF;
constexpr uint32_t COLOR_CLOCK = 0xFFFFFFFF;
constexpr uint32_t COLOR_LABEL = 0x8C000000; //!< behind a text on a curve
constexpr uint32_t COLOR_KODI = 0xFFA78BFA;
constexpr uint32_t COLOR_KODI_TEXT = 0xFF1B1033; //!< on COLOR_KODI
constexpr uint32_t COLOR_OTHER = 0xFF76828C;
constexpr std::array<uint32_t, 4> CORE_COLORS = {0xFF3DDC84, 0xFF3F8CFF, 0xFFFFB547, 0xFFFF6AD5};

// Sizes for a 1080 pixel high screen
constexpr float MARGIN = 8.0f;
constexpr float PADDING = 12.0f;
constexpr float BAR_WIDTH = 44.0f;
constexpr float BAR_GAP = 14.0f;
constexpr float BAR_HEIGHT = 150.0f;
constexpr float ROW_HEIGHT = 44.0f;
constexpr float ROW_GAP = 8.0f;
constexpr float PLOT_WIDTH = 300.0f;
constexpr float TOTAL_GAP = 26.0f; //!< between the last core's bar and the total's in bars mode
//! Of the memory's bar and, in history mode, the total's. The graphics below have the same column,
//! so their seconds line up.
constexpr float TOTAL_WIDTH = 48.0f;
constexpr float MEMORY_HEIGHT = 80.0f; //!< in history mode
constexpr float LATE_WIDTH = 4.0f; //!< of the mark for late frames
constexpr float LATE_HEIGHT = 6.0f;

//! 5x7 pixel digits, '#', '%', '.', the letters of RAM and TMP, and a sigma written as 'S', one row per entry, bit 4 is the
//! left column
constexpr std::string_view GLYPH_CHARS = "0123456789#%S.RAMTP";
constexpr int GLYPH_WIDTH = 5;
constexpr int GLYPH_HEIGHT = 7;
constexpr std::array<std::array<uint8_t, GLYPH_HEIGHT>, 19> GLYPHS = {{
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    {0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A}, {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03},
    {0x1F, 0x10, 0x08, 0x04, 0x08, 0x10, 0x1F}, {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C},
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
}};
//! Size of one glyph pixel
constexpr float FONT = 2.0f;
constexpr float TEXT_HEIGHT = GLYPH_HEIGHT * FONT;
constexpr float LABEL_WIDTH = 3 * (GLYPH_WIDTH + 1) * FONT;

uint32_t Blend(uint32_t dst, uint32_t src)
{
  const uint32_t a = src >> 24;
  if (a == 0xFF)
    return src;

  const uint32_t da = dst >> 24;
  const uint32_t outA = a + da * (255 - a) / 255;
  if (outA == 0)
    return 0;

  uint32_t out = outA << 24;
  for (int shift = 0; shift < 24; shift += 8)
  {
    const uint32_t s = (src >> shift) & 0xFF;
    const uint32_t d = (dst >> shift) & 0xFF;
    out |= ((s * a + d * da * (255 - a) / 255) / outA) << shift;
  }
  return out;
}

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
  if (samples.size() > HISTORY_SAMPLES)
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

CSize CDebugCoreUsage::Prepare(const CRect& view, Graph graph, float size)
{
  m_scale = 0.0f;
  m_redrew = false;
  m_drawTime = {};
  m_drawCpu = {};
  if (graph == Graph::OFF || m_history.empty() || view.IsEmpty())
    return {};

  const float cores = static_cast<float>(m_history.size());
  const bool memory = !m_memory.empty();
  float width = 0.0f;
  float height = 0.0f;
  if (graph == Graph::BARS)
  {
    width = 2 * PADDING + (cores + 1) * BAR_WIDTH + (cores - 1) * BAR_GAP + TOTAL_GAP +
            (memory ? TOTAL_GAP + TOTAL_WIDTH : 0.0f);
    height = 2 * PADDING + 2 * (TEXT_HEIGHT + 6) + BAR_HEIGHT +
             (HasClocks(m_history) ? TEXT_HEIGHT + 4 : 0.0f);
  }
  else
  {
    width = 4 * PADDING + LABEL_WIDTH + PLOT_WIDTH + TOTAL_WIDTH;
    height = 2 * PADDING + cores * ROW_HEIGHT + (cores - 1) * ROW_GAP +
             (memory ? PADDING + MEMORY_HEIGHT : 0.0f) +
             (m_heat.empty() ? 0.0f : ROW_GAP + TEXT_HEIGHT);
  }
  // Shrink the graphic if it would not fit on the screen with many cores
  const float scale =
      std::min({std::max(view.Height() / 1080.0f, 0.5f) * size, (view.Width() - 2 * MARGIN) / width,
                (view.Height() - 2 * MARGIN) / height});
  if (scale <= 0.0f)
    return {};
  const auto w = static_cast<unsigned int>(std::lround(width * scale));
  const auto h = static_cast<unsigned int>(std::lround(height * scale));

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
  const int w = static_cast<int>(m_drawWidth);
  const int h = static_cast<int>(m_drawHeight);
  const auto px = [scale](float value) { return static_cast<int>(std::lround(value * scale)); };
  const int font = std::max(1, px(FONT));

  m_pixels.assign(static_cast<size_t>(w) * h, COLOR_BACKDROP);

  // Most areas are filled over the same background, so the last blend can usually be reused
  uint32_t lastDst = 0;
  uint32_t lastColor = 0;
  uint32_t lastBlend = 0;
  const auto fill = [&](int x1, int y1, int x2, int y2, uint32_t color)
  {
    for (int y = std::max(y1, 0); y < std::min(y2, h); ++y)
    {
      uint32_t* const row = m_pixels.data() + static_cast<size_t>(y) * w;
      const int from = std::max(x1, 0);
      const int to = std::min(x2, w);
      // An opaque colour simply replaces the pixels
      if ((color >> 24) == 0xFF)
      {
        std::fill(row + from, row + std::max(from, to), color);
        continue;
      }
      for (int x = from; x < to; ++x)
      {
        uint32_t& pixel = row[x];
        if (pixel != lastDst || color != lastColor)
        {
          lastDst = pixel;
          lastColor = color;
          lastBlend = Blend(pixel, color);
        }
        pixel = lastBlend;
      }
    }
  };
  const auto textWidth = [&](const std::string& text)
  { return static_cast<int>(text.size()) * (GLYPH_WIDTH + 1) * font - font; };
  const auto text = [&](int x, int y, const std::string& str, uint32_t color = COLOR_TEXT)
  {
    for (const char c : str)
    {
      const auto glyph = GLYPH_CHARS.find(c);
      if (glyph != std::string_view::npos)
      {
        for (int row = 0; row < GLYPH_HEIGHT; ++row)
          for (int col = 0; col < GLYPH_WIDTH; ++col)
            if (GLYPHS[glyph][row] & (0x10 >> col))
              fill(x + col * font, y + row * font, x + (col + 1) * font, y + (row + 1) * font,
                   color);
      }
      x += (GLYPH_WIDTH + 1) * font;
    }
  };

  const auto dashedLine = [&](int x1, int x2, int y, uint32_t color)
  {
    const int dash = std::max(1, px(6.0f));
    const int gap = std::max(1, px(4.0f));
    const int thickness = std::max(1, px(1.5f));
    for (int x = x1; x < x2; x += dash + gap)
      fill(x, y, std::min(x + dash, x2), y + thickness, color);
  };
  const auto outline = [&](int x1, int y1, int x2, int y2)
  {
    const int t = std::max(1, px(2.0f));
    fill(x1, y1, x2, y1 + t, COLOR_TEXT);
    fill(x1, y2 - t, x2, y2, COLOR_TEXT);
    fill(x1, y1, x1 + t, y2, COLOR_TEXT);
    fill(x2 - t, y1, x2, y2, COLOR_TEXT);
  };

  const int padding = px(PADDING);
  const int textHeight = GLYPH_HEIGHT * font;
  const float total = std::clamp(static_cast<float>(m_drawTotal), 0.0f, 100.0f);
  const std::string totalValue = StringUtils::Format("{}%", static_cast<int>(total));
  const auto clockText = [](const Core& core)
  {
    const float clock = core.samples.back().clock;
    return clock > 0.0f ? StringUtils::Format("{:.1f}", static_cast<double>(clock)) : std::string();
  };

  // The memory now: Kodi at the bottom, everything else, and what is free at the top, in GB
  const auto memoryBar = [&](int x, int top, int bottom)
  {
    const Memory& now = m_drawMemory.back();
    const float all = now.kodi + now.other + now.free;
    const auto toY = [&](float size)
    { return bottom - static_cast<int>(std::lround((bottom - top) * size / all)); };
    const int right = x + px(TOTAL_WIDTH);
    const int kodiTop = toY(now.kodi);
    const int otherTop = toY(now.kodi + now.other);
    fill(x, top, right, bottom, COLOR_TRACK);
    fill(x, kodiTop, right, bottom, COLOR_KODI);
    fill(x, otherTop, right, kodiTop, COLOR_OTHER);

    // Each value in the middle of its part, moved up or down where one is too small for it
    const int step = textHeight + font;
    const auto middle = [&](int from, int to) { return (from + to - textHeight) / 2; };
    int kodiY = std::min(middle(kodiTop, bottom), bottom - step);
    int otherY = std::min(middle(otherTop, kodiTop), kodiY - step);
    const int freeY = std::max(std::min(middle(top, otherTop), otherY - step), top + font);
    otherY = std::max(otherY, freeY + step);
    kodiY = std::max(kodiY, otherY + step);

    const auto value = [&](float size, int y, int from, int to, uint32_t color, uint32_t outside)
    {
      const std::string str =
          size < 0.095f
              ? StringUtils::Format("{:.0f}M", static_cast<double>(size) * 1024)
              : StringUtils::Format("{:.{}f}", static_cast<double>(size), size < 99.95f ? 1 : 0);
      const int textX = (x + right - textWidth(str)) / 2;
      const bool inside = y >= from && y + textHeight <= to;
      if (!inside)
        fill(textX - font, y - font / 2, textX + textWidth(str) + font, y + textHeight + font / 2,
             COLOR_BACKDROP);
      text(textX, y, str, inside ? color : outside);
    };
    // Orange from twice the free memory the verdict warns at
    const float low = CDebugVerdict::LowMemory(all);
    const uint32_t freeColor = now.free < low       ? COLOR_HIGH
                               : now.free < 2 * low ? COLOR_MEDIUM
                                                    : COLOR_TEXT;
    value(now.kodi, kodiY, kodiTop, bottom, COLOR_KODI_TEXT, COLOR_KODI);
    value(now.other, otherY, otherTop, kodiTop, COLOR_CLOCK, COLOR_TEXT);
    value(now.free, freeY, top, otherTop, freeColor, freeColor);
  };

  if (graph == Graph::BARS)
  {
    const int barTop = padding + textHeight + px(6.0f);
    const int barBottom = barTop + px(BAR_HEIGHT);
    for (size_t core = 0; core < m_drawHistory.size(); ++core)
    {
      const Core& data = m_drawHistory[core];
      const float usage = std::clamp(data.samples.back().usage, 0.0f, 100.0f);
      // Rounded from the absolute position, so the error does not add up over many cores
      const float barLeft = PADDING + static_cast<float>(core) * (BAR_WIDTH + BAR_GAP);
      const int x = px(barLeft);
      const int barWidth = px(barLeft + BAR_WIDTH) - x;
      const int top = barBottom - static_cast<int>(std::lround((barBottom - barTop) * usage / 100));
      fill(x, barTop, x + barWidth, barBottom, COLOR_TRACK);
      fill(x, top, x + barWidth, barBottom, UsageColor(usage));

      const std::string clock = clockText(data);
      if (!clock.empty())
      {
        const int mark =
            barBottom - static_cast<int>(std::lround((barBottom - barTop) *
                                                     data.samples.back().clock / data.maxClock));
        fill(x - px(3.0f), mark, x + barWidth + px(3.0f), mark + std::max(1, px(3.0f)),
             COLOR_CLOCK);
        text(x + (barWidth - textWidth(clock)) / 2, barBottom + px(10.0f) + textHeight, clock,
             COLOR_CLOCK);
      }

      const std::string value = StringUtils::Format("{:.0f}%", static_cast<double>(usage));
      const int valueX = x + (barWidth - textWidth(value)) / 2;
      const int valueY = std::max(top - textHeight - font, padding);
      // The clock's mark can be behind it
      if (!clock.empty())
        fill(valueX - font, valueY - font / 2, valueX + textWidth(value) + font,
             valueY + textHeight + font / 2, COLOR_LABEL);
      text(valueX, valueY, value);
      const std::string label = StringUtils::Format("#{}", data.id);
      text(x + (barWidth - textWidth(label)) / 2, barBottom + px(6.0f), label);
    }

    // The average of all cores across their bars, and the total in a bar of its own
    const float coresRight =
        PADDING + static_cast<float>(m_drawHistory.size()) * (BAR_WIDTH + BAR_GAP) - BAR_GAP;
    const int totalTop =
        barBottom - static_cast<int>(std::lround((barBottom - barTop) * total / 100));
    dashedLine(padding - px(4.0f), px(coresRight + 4.0f), totalTop, COLOR_LINE);

    const int separator = px(coresRight + TOTAL_GAP / 2);
    fill(separator, barTop, separator + std::max(1, px(1.0f)), barBottom, COLOR_SEPARATOR);

    const int x = px(coresRight + TOTAL_GAP);
    const int barWidth = px(coresRight + TOTAL_GAP + BAR_WIDTH) - x;
    fill(x, barTop, x + barWidth, barBottom, COLOR_TRACK);
    fill(x, totalTop, x + barWidth, barBottom, UsageColor(total));
    outline(x, totalTop, x + barWidth, barBottom);
    text(x + (barWidth - textWidth(totalValue)) / 2,
         std::max(totalTop - textHeight - font, padding), totalValue);
    text(x + (barWidth - textWidth("S")) / 2, barBottom + px(6.0f), "S");
    if (!m_drawMemory.empty())
    {
      const int memoryX = px(coresRight + 2 * TOTAL_GAP + BAR_WIDTH);
      memoryBar(memoryX, barTop, barBottom);
      text(memoryX + (px(TOTAL_WIDTH) - textWidth("RAM")) / 2, barBottom + px(6.0f), "RAM");
    }
    return;
  }

  const int plotX = padding + px(LABEL_WIDTH) + padding;
  const bool memory = !m_drawMemory.empty();
  const int totalWidth = px(TOTAL_WIDTH);
  const int plotWidth = w - plotX - padding - totalWidth - padding;
  // A red mark at the bottom of the curves in each second with late frames
  const auto lateMarks = [&](int bottom)
  {
    for (size_t i = 0; i < m_drawLate.size(); ++i)
    {
      if (m_drawLate[i] == 0)
        continue;
      const size_t position = HISTORY_SAMPLES - m_drawLate.size() + i;
      const int width = std::max(1, px(LATE_WIDTH));
      const int x = plotX + static_cast<int>(position * static_cast<size_t>(plotWidth - width) /
                                             (HISTORY_SAMPLES - 1));
      fill(x, bottom - px(LATE_HEIGHT), x + width, bottom, COLOR_HIGH);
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

    fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);
    const std::string clock = clockText(data);
    const int labelGap = clock.empty() ? 0 : px(8.0f);
    const int labelTop =
        (top + bottom - (clock.empty() ? textHeight : 2 * textHeight + labelGap)) / 2;
    text(padding, labelTop, StringUtils::Format("#{}", data.id));
    text(padding, labelTop + textHeight + labelGap, clock, COLOR_CLOCK);

    // The newest sample is at the right edge
    const auto toY = [&](float usage)
    {
      return bottom -
             static_cast<int>(std::lround((bottom - top) * std::clamp(usage, 0.0f, 100.0f) / 100));
    };
    int prevY = -1;
    int firstX = plotWidth;
    for (int x = 0; x < plotWidth; ++x)
    {
      const float position = static_cast<float>(x) * (HISTORY_SAMPLES - 1) /
                                 static_cast<float>(std::max(plotWidth - 1, 1)) -
                             static_cast<float>(HISTORY_SAMPLES - samples.size());
      if (position < 0.0f)
        continue;
      const auto index = std::min(static_cast<size_t>(position), samples.size() - 1);
      const float fraction = position - static_cast<float>(index);
      const float usage =
          index + 1 < samples.size()
              ? samples[index].usage + (samples[index + 1].usage - samples[index].usage) * fraction
              : samples[index].usage;
      const int y = toY(usage);
      firstX = std::min(firstX, x);
      fill(plotX + x, y, plotX + x + 1, bottom, (color & 0x00FFFFFF) | 0x5A000000);
      const int fromY = prevY < 0 ? y : prevY;
      fill(plotX + x, std::min(fromY, y), plotX + x + 1, std::max(fromY, y) + px(2.0f), color);
      prevY = y;
    }

    // This core's average over the samples shown
    float sum = 0.0f;
    for (const Sample& sample : samples)
      sum += sample.usage;
    dashedLine(plotX + firstX, plotX + plotWidth, toY(sum / static_cast<float>(samples.size())),
               color);

    lateMarks(bottom);

    // The clock in steps, with its maximum at the top
    const int thickness = std::max(1, px(2.0f));
    prevY = -1;
    for (int x = firstX; x < plotWidth; ++x)
    {
      const float position = static_cast<float>(x) * (HISTORY_SAMPLES - 1) /
                                 static_cast<float>(std::max(plotWidth - 1, 1)) -
                             static_cast<float>(HISTORY_SAMPLES - samples.size());
      const auto index =
          std::min(static_cast<size_t>(std::lround(std::max(position, 0.0f))), samples.size() - 1);
      if (samples[index].clock <= 0.0f)
      {
        prevY = -1;
        continue;
      }
      const int y = bottom - thickness -
                    static_cast<int>(std::lround((bottom - top - thickness) * samples[index].clock /
                                                 data.maxClock));
      const int fromY = prevY < 0 ? y : prevY;
      fill(plotX + x, std::min(fromY, y), plotX + x + 1, std::max(fromY, y) + thickness,
           COLOR_CLOCK);
      prevY = y;
    }

    const std::string value =
        StringUtils::Format("{:.0f}%", static_cast<double>(samples.back().usage));
    const int valueX = plotX + plotWidth - textWidth(value) - 2 * font;
    // Below a clock at its maximum
    const int valueY = top + (clock.empty() ? font : px(6.0f));
    if (!clock.empty())
      fill(valueX - font, valueY - font / 2, plotX + plotWidth, valueY + textHeight + font / 2,
           COLOR_LABEL);
    text(valueX, valueY, value);
  }

  // The total of all cores in a bar as high as all rows, made of one segment per core in its
  // colour, from #0 at the bottom. The total is the cores' average, so a core's segment is its
  // usage divided by the number of cores. The segments come from the same samples as the rows,
  // the label is the system's total.
  const int x = plotX + plotWidth + padding;
  const int barTop = padding + textHeight + font;
  const int barBottom =
      px(PADDING + static_cast<float>(m_drawHistory.size()) * (ROW_HEIGHT + ROW_GAP) - ROW_GAP);
  const auto toBarY = [&](float usage)
  { return barBottom - static_cast<int>(std::lround((barBottom - barTop) * usage / 100)); };
  fill(x, barTop, x + totalWidth, barBottom, COLOR_TRACK);
  float stacked = 0.0f;
  for (size_t core = 0; core < m_drawHistory.size(); ++core)
  {
    const float share = std::clamp(m_drawHistory[core].samples.back().usage, 0.0f, 100.0f) /
                        static_cast<float>(m_drawHistory.size());
    // Rounded from the running sum, so the segments meet without gaps
    fill(x, toBarY(std::min(stacked + share, 100.0f)), x + totalWidth, toBarY(stacked),
         CORE_COLORS[core % CORE_COLORS.size()]);
    stacked += share;
  }
  const int totalTop = toBarY(std::min(stacked, 100.0f));
  outline(x, totalTop, x + totalWidth, barBottom);
  text(x + (totalWidth - textWidth(totalValue)) / 2,
       std::max(totalTop - textHeight - font, padding / 2), totalValue);

  // The temperature in the System line's colours
  if (!m_drawHeat.empty())
  {
    const int bottom = h - padding;
    const int top = bottom - textHeight;
    text(padding, top, "TMP");
    fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);
    for (size_t i = 0; i < m_drawHeat.size(); ++i)
    {
      const auto toX = [&](size_t sample)
      { return plotX + static_cast<int>(sample * plotWidth / HISTORY_SAMPLES); };
      const size_t position = HISTORY_SAMPLES - m_drawHeat.size() + i;
      fill(toX(position), top, toX(position + 1), bottom,
           m_drawHeat[i] == 0   ? COLOR_LOW
           : m_drawHeat[i] <= 2 ? COLOR_MEDIUM
                                : COLOR_HIGH);
    }
  }

  if (!memory)
    return;

  // The memory over the last minute, stacked like the bar beside it, which has the values
  const int top = barBottom + padding;
  const int bottom = top + px(MEMORY_HEIGHT);
  text(padding, (top + bottom - textHeight) / 2, "RAM");
  fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);
  for (int column = 0; column < plotWidth; ++column)
  {
    const float position = static_cast<float>(column) * (HISTORY_SAMPLES - 1) /
                               static_cast<float>(std::max(plotWidth - 1, 1)) -
                           static_cast<float>(HISTORY_SAMPLES - m_drawMemory.size());
    if (position < 0.0f)
      continue;
    const auto index = std::min(static_cast<size_t>(position), m_drawMemory.size() - 1);
    const Memory& from = m_drawMemory[index];
    const Memory& to = m_drawMemory[std::min(index + 1, m_drawMemory.size() - 1)];
    const float fraction = position - static_cast<float>(index);
    const float all = from.kodi + from.other + from.free;
    const float kodi = std::lerp(from.kodi, to.kodi, fraction);
    const float used = std::lerp(from.kodi + from.other, to.kodi + to.other, fraction);
    const auto toMemoryY = [&](float size)
    { return bottom - static_cast<int>(std::lround((bottom - top) * size / all)); };
    fill(plotX + column, toMemoryY(kodi), plotX + column + 1, bottom, COLOR_KODI);
    fill(plotX + column, toMemoryY(used), plotX + column + 1, toMemoryY(kodi), COLOR_OTHER);
  }
  lateMarks(bottom);
  memoryBar(x, top, bottom);
}
