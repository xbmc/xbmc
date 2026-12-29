/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugSystemInfo.h"

#include "DebugEvents.h"
#include "DebugFrameTime.h"
#include "ServiceBroker.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/TextureFormats.h"
#include "utils/StringUtils.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string_view>
#include <utility>

#if defined(TARGET_POSIX)
#include <unistd.h>
#endif
#if defined(TARGET_ANDROID)
#include <dlfcn.h>
#endif

namespace
{
constexpr auto SAMPLE_INTERVAL = std::chrono::seconds(1);
// Longer gaps mean the overlay was hidden, so the history would have a hole
constexpr auto MAX_SAMPLE_GAP = std::chrono::seconds(3);
// Two thirds of a second after the Threads line and a third after the Cores line, see
// DebugThreadUsage.cpp
constexpr auto SAMPLE_PHASE = std::chrono::milliseconds(667);
constexpr size_t HISTORY_SAMPLES = 60;
#if defined(TARGET_ANDROID)
// Android returns NaN for the thermal headroom if it is asked for more often
constexpr auto HEADROOM_INTERVAL = std::chrono::seconds(10);
#endif

constexpr uint32_t COLOR_BACKDROP = 0xAA000000;
constexpr uint32_t COLOR_TRACK = 0x26FFFFFF;
constexpr uint32_t COLOR_TEXT = 0xFFE6E6E6;
constexpr uint32_t COLOR_LOW = 0xFF3DDC84;
constexpr uint32_t COLOR_MEDIUM = 0xFFFFB547;
constexpr uint32_t COLOR_HIGH = 0xFFE5484D;
constexpr uint32_t COLOR_LINE = 0xE6FFFFFF;
constexpr uint32_t COLOR_GPU = 0xFF3F8CFF;
constexpr uint32_t COLOR_MAX = 0x30FFFFFF;

// ASS override colours (&HBBGGRR&) of the same green, amber and red
constexpr std::string_view ASS_LOW = "{\\c&H84DC3D&}";
constexpr std::string_view ASS_MEDIUM = "{\\c&H47B5FF&}";
constexpr std::string_view ASS_HIGH = "{\\c&H4D48E5&}";
constexpr std::string_view ASS_RESET = "{\\c}";

// Sizes for a 1080 pixel high screen
constexpr float MARGIN = 8.0f;
constexpr float PADDING = 12.0f;
// Laid out like the CPU cores history above it, two rows high
constexpr float PLOT_WIDTH = 300.0f;
constexpr float PLOT_HEIGHT = 96.0f;
constexpr float TOTAL_WIDTH = 48.0f;

//! 5x7 pixel digits, '.', '%' and the letters of the heading, one row per entry, bit 4 is the left column
constexpr std::string_view GLYPH_CHARS = "0123456789.%maxslte";
constexpr int GLYPH_WIDTH = 5;
constexpr int GLYPH_HEIGHT = 7;
constexpr std::array<std::array<uint8_t, GLYPH_HEIGHT>, 19> GLYPHS = {{
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}, {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03},
    {0x00, 0x00, 0x1A, 0x15, 0x15, 0x15, 0x15}, {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F},
    {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11}, {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E},
    {0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06},
    {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E},
}};
constexpr float FONT = 2.0f;
// The text doesn't get smaller than one pixel per dot, so a smaller graphic has no room for it
constexpr float MIN_SCALE = 0.15f;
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

//! Share of the frame budget: up to 60% is fine, up to 90% tight, above that frames drop
uint32_t BudgetColor(float ms, float budgetMs)
{
  if (ms > budgetMs * 0.9f)
    return COLOR_HIGH;
  return ms > budgetMs * 0.6f ? COLOR_MEDIUM : COLOR_LOW;
}

std::string_view BudgetAss(float ms, float budgetMs)
{
  const uint32_t color = BudgetColor(ms, budgetMs);
  return color == COLOR_HIGH ? ASS_HIGH : color == COLOR_MEDIUM ? ASS_MEDIUM : ASS_LOW;
}

std::string ReadLine(const std::string& path)
{
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return line;
}

std::string FormatBytes(uint64_t bytes)
{
  const double mb = static_cast<double>(bytes) / (1024 * 1024);
  return mb < 1024 ? StringUtils::Format("{:.0f} MB", mb)
                   : StringUtils::Format("{:.1f} GB", mb / 1024);
}
} // namespace

struct CDebugSystemInfo::Thermal
{
#if defined(TARGET_ANDROID)
  using Acquire = void* (*)();
  using Status = int (*)(void*);
  using Headroom = float (*)(void*, int);
  using Release = void (*)(void*);

  void* lib = nullptr;
  void* manager = nullptr;
  Status status = nullptr;
  Headroom headroom = nullptr;
  Release release = nullptr;

  // The thermal API needs Android 11 (headroom Android 12) and is not in the NDK Kodi targets
  Thermal()
  {
    lib = dlopen("libandroid.so", RTLD_NOW);
    if (!lib)
      return;
    const auto acquire = reinterpret_cast<Acquire>(dlsym(lib, "AThermal_acquireManager"));
    status = reinterpret_cast<Status>(dlsym(lib, "AThermal_getCurrentThermalStatus"));
    headroom = reinterpret_cast<Headroom>(dlsym(lib, "AThermal_getThermalHeadroom"));
    release = reinterpret_cast<Release>(dlsym(lib, "AThermal_releaseManager"));
    if (acquire && status && release)
      manager = acquire();
  }
  ~Thermal()
  {
    if (manager)
      release(manager);
    if (lib)
      dlclose(lib);
  }
#endif
};

CDebugSystemInfo::CDebugSystemInfo(CDebugDrawThread& drawThread) : m_drawThread(drawThread)
{
}

CDebugSystemInfo::~CDebugSystemInfo()
{
  Reset();
}

void CDebugSystemInfo::PrepareSources()
{
#if defined(TARGET_POSIX)
  if (!m_clustersRead)
    ReadClusters();
#endif
#if defined(TARGET_ANDROID)
  m_thermal = std::make_unique<Thermal>();
  m_read.thermalHeadroom = -1.0f;
  if (m_thermal->manager && m_thermal->headroom)
  {
    const float headroom = m_thermal->headroom(m_thermal->manager, 0);
    if (!std::isnan(headroom))
      m_read.thermalHeadroom = headroom;
  }
  m_nextHeadroom = std::chrono::steady_clock::now() + HEADROOM_INTERVAL;
#endif
}

void CDebugSystemInfo::Read()
{
#if defined(TARGET_POSIX)
  m_read.clockKHz.clear();
  for (const auto& cores : m_clusters)
  {
    m_read.clockKHz.push_back(std::atoi(
        ReadLine(StringUtils::Format("/sys/devices/system/cpu/cpu{}/cpufreq/scaling_cur_freq",
                                     cores.front()))
            .c_str()));
  }

  const std::string statm = ReadLine("/proc/self/statm");
  const auto fields = StringUtils::Split(statm, ' ');
  m_read.kodiBytes = fields.size() > 1 ? std::strtoull(fields[1].c_str(), nullptr, 10) *
                                             static_cast<uint64_t>(sysconf(_SC_PAGESIZE))
                                       : 0;
  m_read.availableBytes = 0;
  m_read.totalBytes = 0;
  std::ifstream meminfo("/proc/meminfo");
  for (std::string line; std::getline(meminfo, line);)
  {
    if (StringUtils::StartsWith(line, "MemTotal:"))
    {
      m_read.totalBytes = std::strtoull(line.c_str() + 9, nullptr, 10) * 1024;
    }
    else if (StringUtils::StartsWith(line, "MemAvailable:"))
    {
      m_read.availableBytes = std::strtoull(line.c_str() + 13, nullptr, 10) * 1024;
      break;
    }
  }

  // Mali reports kHz
  const std::string gpu = ReadLine("/sys/class/misc/mali0/device/cur_freq");
  m_read.gpuMHz = gpu.empty() ? -1 : std::atoi(gpu.c_str()) / 1000;
#endif

#if defined(TARGET_ANDROID)
  m_read.thermalStatus =
      m_thermal && m_thermal->manager ? m_thermal->status(m_thermal->manager) : -1;
  const auto now = std::chrono::steady_clock::now();
  if (m_thermal && m_thermal->manager && m_thermal->headroom && now >= m_nextHeadroom)
  {
    // Shows the last valid value in between
    const float headroom = m_thermal->headroom(m_thermal->manager, 0);
    if (!std::isnan(headroom))
      m_read.thermalHeadroom = headroom;
    m_nextHeadroom = now + HEADROOM_INTERVAL;
  }
#endif
}

void CDebugSystemInfo::ReadClusters()
{
  m_clustersRead = true;
#if defined(TARGET_POSIX)
  // Cores with the same cpufreq policy run at the same clock
  std::map<std::string, std::vector<int>> policies;
  for (int core = 0; core < 64; ++core)
  {
    const std::string path = StringUtils::Format("/sys/devices/system/cpu/cpu{}/cpufreq", core);
    if (ReadLine(path + "/scaling_cur_freq").empty())
    {
      if (core > 0 &&
          access(StringUtils::Format("/sys/devices/system/cpu/cpu{}", core).c_str(), F_OK) != 0)
        break;
      continue;
    }
    char resolved[PATH_MAX];
    const std::string policy =
        realpath(path.c_str(), resolved) ? std::string(resolved) : std::to_string(core);
    policies[policy].push_back(core);
  }
  for (auto& [policy, cores] : policies)
    m_clusters.push_back(std::move(cores));
  std::sort(m_clusters.begin(), m_clusters.end());
#endif
}

void CDebugSystemInfo::Update(bool timeFrames)
{
  KODI::DEBUG_FRAME_TIME::SetEnabled(timeFrames);

  if (m_readJob.TakeDone())
    m_readings = m_read;

  const auto now = std::chrono::steady_clock::now();
  if (now < m_nextSample)
    return;
  m_nextSample = now - (now.time_since_epoch() - SAMPLE_PHASE) % SAMPLE_INTERVAL + SAMPLE_INTERVAL;
  if (2 * (m_nextSample - now) < SAMPLE_INTERVAL)
    m_nextSample += SAMPLE_INTERVAL;
  if (now - m_lastSample > MAX_SAMPLE_GAP)
  {
    m_history.clear();
    m_lateTotal = 0;
    m_lateSeconds = 0.0f;
    // Drop the frames timed before the overlay was hidden
    KODI::DEBUG_FRAME_TIME::Take();
    KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::FRAME_TIMES);
    m_overlaySum = {};
    m_graphicsSum = {};
    m_overlayMax = {};
    m_graphicsMax = {};
    m_textMax = {};
    m_textMaxCpu = {};
    m_layoutMax = {};
    m_graphicMax = {};
    m_graphicMaxDraw = {};
    m_graphicMaxDrawCpu = {};
    m_graphMaxRects = 0;
    m_graphMaxBytes = 0;
    m_overlayFrames = 0;
    m_current = {};
    m_overlayMs = -1.0f;
    m_readings = {};
    m_lastSample = now;
    return;
  }
  const float elapsedMs = std::chrono::duration<float, std::milli>(now - m_lastSample).count();
  m_lastSample = now;

  const auto frames = KODI::DEBUG_FRAME_TIME::Take();
  if (m_overlayFrames > 0)
  {
    const auto frameCount = static_cast<float>(m_overlayFrames);
    m_overlayMs = std::chrono::duration<float, std::milli>(m_overlaySum).count() / frameCount;
    m_graphicsMs = std::chrono::duration<float, std::milli>(m_graphicsSum).count() / frameCount;
    m_overlayMaxMs = std::chrono::duration<float, std::milli>(m_overlayMax).count();
    m_graphicsMaxMs = std::chrono::duration<float, std::milli>(m_graphicsMax).count();
    m_textMaxMs = std::chrono::duration<float, std::milli>(m_textMax).count();
    m_textMaxCpuMs = std::chrono::duration<float, std::milli>(m_textMaxCpu).count();
    m_layoutMaxMs = std::chrono::duration<float, std::milli>(m_layoutMax).count();
    m_graphMaxRectsShown = m_graphMaxRects;
    m_graphMaxBytesShown = m_graphMaxBytes;
    for (size_t i = 0; i < m_graphicMax.size(); ++i)
    {
      m_graphicMaxMs[i] = std::chrono::duration<float, std::milli>(m_graphicMax[i]).count();
      m_graphicMaxDrawMs[i] = std::chrono::duration<float, std::milli>(m_graphicMaxDraw[i]).count();
      m_graphicMaxDrawCpuMs[i] =
          std::chrono::duration<float, std::milli>(m_graphicMaxDrawCpu[i]).count();
    }
  }
  m_overlaySum = {};
  m_graphicsSum = {};
  m_overlayMax = {};
  m_graphicsMax = {};
  m_textMax = {};
  m_textMaxCpu = {};
  m_layoutMax = {};
  m_graphicMax = {};
  m_graphicMaxDraw = {};
  m_graphicMaxDrawCpu = {};
  m_graphMaxRects = 0;
  m_graphMaxBytes = 0;
  m_overlayFrames = 0;
  const float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  m_budgetMs = fps > 0.0f ? 1000.0f / fps : 0.0f;
  KODI::DEBUG_FRAME_TIME::SetBudget(m_budgetMs);
  // Time per frame times the frames drawn in this second gives the share of the second
  using KODI::DEBUG_FRAME_TIME::HAS_THREAD_CPU_TIME;
  const float busyMs = frames.cpuMs * static_cast<float>(frames.frames);
  const float gpuBusyMs = frames.gpuMs * static_cast<float>(frames.frames);
  m_current = {frames.averageMs,
               frames.maxMs,
               frames.gpuMs,
               HAS_THREAD_CPU_TIME ? frames.cpuMs : -1.0f,
               HAS_THREAD_CPU_TIME ? 100.0f * busyMs / elapsedMs : -1.0f,
               frames.gpuMs >= 0.0f ? 100.0f * gpuBusyMs / elapsedMs : -1.0f,
               frames.overBudget,
               frames.late,
               KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::FRAME_TIMES),
               m_budgetMs};
  m_lateTotal += frames.late;
  m_lateSeconds += elapsedMs / 1000.0f;
  if (frames.frames > 0)
  {
    m_history.push_back(m_current);
    if (m_history.size() > HISTORY_SAMPLES)
      m_history.erase(m_history.begin());
    m_changed = true;
  }

  // Reading the CPU clusters and setting up the thermal manager the first time took over 100 ms
  // on a Fire TV Stick 4K Max, and reading the files below 4 to 5 ms each second, so both run on
  // the draw thread. It runs its jobs in order, so the first reading follows the setup.
  if (!m_setupStarted)
  {
    m_setupStarted = true;
    m_setupJob.Start(m_drawThread, [this] { PrepareSources(); });
  }
  if (!m_readJob.Busy())
    m_readJob.Start(m_drawThread, [this] { Read(); });
}

std::string CDebugSystemInfo::GetSystemSummary() const
{
  if (m_lastSample == std::chrono::steady_clock::time_point{})
    return {};

  std::string summary;
  if (!m_readings.clockKHz.empty())
  {
    std::vector<std::string> clocks;
    for (const int kHz : m_readings.clockKHz)
      clocks.push_back(StringUtils::Format("{:.2f}", kHz / 1e6));
    summary += "CPU " + StringUtils::Join(clocks, " / ") + " GHz  ";
  }
  if (m_readings.kodiBytes > 0)
  {
    summary += "RAM Kodi " + FormatBytes(m_readings.kodiBytes);
    if (m_readings.availableBytes > 0)
      summary += ", free " + FormatBytes(m_readings.availableBytes);
    summary += "  ";
  }
  if (m_readings.thermalStatus >= 0)
  {
    static constexpr std::array<std::string_view, 7> names = {
        "ok", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
    const std::string_view name = m_readings.thermalStatus < static_cast<int>(names.size())
                                      ? names[m_readings.thermalStatus]
                                      : "?";
    const std::string_view color = m_readings.thermalStatus == 0   ? ASS_LOW
                                   : m_readings.thermalStatus <= 2 ? ASS_MEDIUM
                                                                   : ASS_HIGH;
    summary += StringUtils::Format("Thermal {}{}", color, name);
    if (m_readings.thermalHeadroom >= 0.0f && !std::isnan(m_readings.thermalHeadroom))
      summary += StringUtils::Format(" {:.2f}", m_readings.thermalHeadroom);
    summary += ASS_RESET;
  }
  StringUtils::TrimRight(summary);
  return summary;
}

void CDebugSystemInfo::AddOverlayTime(std::chrono::nanoseconds total,
                                      std::chrono::nanoseconds graphics,
                                      const std::array<std::chrono::nanoseconds, 3>& graphic,
                                      const std::array<std::chrono::nanoseconds, 3>& draw,
                                      std::chrono::nanoseconds totalCpu,
                                      std::chrono::nanoseconds graphicsCpu,
                                      const std::array<std::chrono::nanoseconds, 3>& drawCpu,
                                      unsigned int graphRects,
                                      size_t graphBytes)
{
  m_overlaySum += total;
  m_graphicsSum += graphics;
  m_overlayMax = std::max(m_overlayMax, total);
  m_graphicsMax = std::max(m_graphicsMax, graphics);
  if (total - graphics > m_textMax)
  {
    m_textMax = total - graphics;
    m_textMaxCpu = totalCpu - graphicsCpu;
  }
  for (size_t i = 0; i < graphic.size(); ++i)
  {
    if (graphic[i] > m_graphicMax[i])
    {
      m_graphicMax[i] = graphic[i];
      m_graphicMaxDraw[i] = draw[i];
      m_graphicMaxDrawCpu[i] = drawCpu[i];
      if (i == 0)
      {
        m_graphMaxRects = graphRects;
        m_graphMaxBytes = graphBytes;
      }
    }
  }
  ++m_overlayFrames;
}

void CDebugSystemInfo::AddTextLayoutTime(std::chrono::nanoseconds time)
{
  m_layoutMax = std::max(m_layoutMax, time);
}

std::string CDebugSystemInfo::GetFrameSummary() const
{
  if (m_budgetMs <= 0.0f || m_current.maxMs <= 0.0f)
    return {};

  // A single slow frame can be a stray one, how many there are says how often the picture stutters
  constexpr size_t OVER_BUDGET_SECONDS = 10;
  int overBudget = 0;
  for (size_t i = m_history.size() - std::min(m_history.size(), OVER_BUDGET_SECONDS);
       i < m_history.size(); ++i)
    overBudget += m_history[i].overBudget;

  const std::string cpu =
      m_current.cpuMs >= 0.0f ? StringUtils::Format(" (cpu {:.1f})", m_current.cpuMs) : "";
  const std::string busy =
      m_current.busyPercent >= 0.0f
          ? StringUtils::Format("{}{:.0f}%{} busy, ", BudgetAss(m_current.busyPercent, 100.0f),
                                m_current.busyPercent, ASS_RESET)
          : "";
  std::string summary = StringUtils::Format(
      "{}{:.1f}{} ms{}, max {}{:.1f}{} of {:.1f} ms, {}{} over{} ({} in {} s), "
      "{}late {}{}{} ({:.1f}/min)",
      BudgetAss(m_current.averageMs, m_budgetMs), m_current.averageMs, ASS_RESET, cpu,
      BudgetAss(m_current.maxMs, m_budgetMs), m_current.maxMs, ASS_RESET, m_budgetMs,
      m_current.overBudget > 0 ? ASS_HIGH : ASS_LOW, m_current.overBudget, ASS_RESET, overBudget,
      OVER_BUDGET_SECONDS, busy, m_current.late > 0 ? ASS_HIGH : ASS_LOW, m_lateTotal, ASS_RESET,
      m_lateSeconds > 0.0f ? 60.0f * static_cast<float>(m_lateTotal) / m_lateSeconds : 0.0f);
  if (m_current.gpuMs >= 0.0f || m_readings.gpuMHz > 0)
  {
    summary += "  GPU";
    if (m_current.gpuMs >= 0.0f)
      summary +=
          StringUtils::Format(" {}{:.1f} ms, {:.0f}%{}", BudgetAss(m_current.gpuPercent, 100.0f),
                              m_current.gpuMs, m_current.gpuPercent, ASS_RESET);
    if (m_readings.gpuMHz > 0)
      summary += StringUtils::Format(" @ {} MHz", m_readings.gpuMHz);
  }
  return summary;
}

std::string CDebugSystemInfo::GetOverlaySummary() const
{
  if (m_overlayMs < 0.0f)
    return {};

  // What the overlay costs the render thread: the average and slowest frame, the slowest frames of
  // the text and of each graphic, the part of the text's the thread actually ran, and the
  // rectangles and bytes of the frame size graph's slowest upload.
  std::string graphUpload;
  if (m_graphMaxBytesShown >= 1024 * 1024)
    graphUpload = StringUtils::Format("{:.1f} MB", static_cast<double>(m_graphMaxBytesShown) /
                                                       (1024.0 * 1024.0));
  else if (m_graphMaxBytesShown >= 1024)
    graphUpload =
        StringUtils::Format("{:.0f} kB", static_cast<double>(m_graphMaxBytesShown) / 1024.0);
  else
    graphUpload = StringUtils::Format("{} B", m_graphMaxBytesShown);

  using KODI::DEBUG_FRAME_TIME::HAS_THREAD_CPU_TIME;
  return StringUtils::Format(
      "{:.1f} ms, max {:.1f} · text {:.1f}{} · graphics {:.1f}, "
      "max {:.1f}: graph {:.1f} ({} in {} parts), cpu {:.1f}, frames {:.1f}",
      m_overlayMs, m_overlayMaxMs, m_textMaxMs,
      HAS_THREAD_CPU_TIME ? StringUtils::Format(" (cpu {:.1f})", m_textMaxCpuMs) : std::string(),
      m_graphicsMs, m_graphicsMaxMs, m_graphicMaxMs[0], graphUpload, m_graphMaxRectsShown,
      m_graphicMaxMs[1], m_graphicMaxMs[2]);
}

std::string CDebugSystemInfo::GetBackgroundSummary() const
{
  if (m_overlayMs < 0.0f)
    return {};

  // What the overlay's own threads did for the slowest frames above, which costs no frames: the
  // slowest libass layout on DebugText, and drawing each graphic on DebugDraw, as wall time / the
  // time the thread actually ran.
  const auto drawing = [this](size_t graphic)
  {
    std::string text = StringUtils::Format("{:.1f}", m_graphicMaxDrawMs[graphic]);
    if (KODI::DEBUG_FRAME_TIME::HAS_THREAD_CPU_TIME)
      text += StringUtils::Format("/{:.1f}", m_graphicMaxDrawCpuMs[graphic]);
    return text;
  };
  return StringUtils::Format("libass {:.1f} · drawing graph {}, cpu {}, frames {} ms",
                             m_layoutMaxMs, drawing(0), drawing(1), drawing(2));
}

CSize CDebugSystemInfo::Prepare(const CRect& view, float size, float maxScale, float maxHeight)
{
  m_scale = 0.0f;
  m_redrew = false;
  m_drawTime = {};
  m_drawCpu = {};
  if (m_history.empty() || m_budgetMs <= 0.0f || view.IsEmpty())
    return {};

  const float width = 4 * PADDING + LABEL_WIDTH + PLOT_WIDTH + TOTAL_WIDTH;
  const float height = 2.5f * PADDING + GLYPH_HEIGHT * FONT + PLOT_HEIGHT;
  const float scale =
      std::min({maxScale > 0.0f ? maxScale : std::max(view.Height() / 1080.0f, 0.5f) * size,
                (view.Width() - 2 * MARGIN) / width, maxHeight / height});
  if (scale < MIN_SCALE)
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
  bool created = false;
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
    created = true;
  }
  if (!m_textures[m_front])
    return {};

  // A new sample is drawn one frame later, so that its upload doesn't add to the CPU graphic's in
  // the same frame. A new texture is drawn right away.
  if (m_changed && !created && !m_redrawDue)
  {
    m_redrawDue = true;
  }
  else if (m_changed && !m_job.Busy() && w == m_width && h == m_height)
  {
    m_redrawDue = false;
    m_drawHistory = m_history;
    m_drawBudgetMs = m_budgetMs;
    m_drawWidth = w;
    m_drawHeight = h;
    m_job.Start(m_drawThread, [this, scale] { Draw(scale); });
    m_changed = false;
  }

  m_scale = scale;
  return {static_cast<float>(w), static_cast<float>(h)};
}

void CDebugSystemInfo::RenderAt(const CPoint& position) const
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

void CDebugSystemInfo::Reset()
{
  m_job.Wait();
  m_job.TakeDone();
  KODI::DEBUG_FRAME_TIME::SetEnabled(false);
  m_lastSample = {};
  m_nextSample = {};
  m_overlaySum = {};
  m_graphicsSum = {};
  m_overlayMax = {};
  m_graphicsMax = {};
  m_textMax = {};
  m_textMaxCpu = {};
  m_layoutMax = {};
  m_graphicMax = {};
  m_graphicMaxDraw = {};
  m_graphicMaxDrawCpu = {};
  m_graphMaxRects = 0;
  m_graphMaxBytes = 0;
  m_overlayFrames = 0;
  m_overlayMs = -1.0f;
  m_graphicsMs = -1.0f;
  m_history = {};
  m_lateTotal = 0;
  m_lateSeconds = 0.0f;
  m_redrawDue = false;
  m_current = {};
  m_setupJob.Wait();
  m_setupJob.TakeDone();
  m_setupStarted = false;
  m_readJob.Wait();
  m_readJob.TakeDone();
  m_readings = {};
  m_read = {};
  m_thermal.reset();
  m_nextHeadroom = {};
  m_pixels = std::vector<uint32_t>();
  m_textures = {};
  m_front = 0;
  m_uploaded = false;
  m_scale = 0.0f;
  m_width = 0;
  m_height = 0;
}

void CDebugSystemInfo::Draw(float scale)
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
  const auto dashedLine = [&](int x1, int x2, int y)
  {
    const int dash = std::max(1, px(6.0f));
    const int gap = std::max(1, px(4.0f));
    const int thickness = std::max(1, px(1.5f));
    for (int x = x1; x < x2; x += dash + gap)
      fill(x, y, std::min(x + dash, x2), y + thickness, COLOR_LINE);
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
  const int plotX = padding + px(LABEL_WIDTH) + padding;
  const int totalWidth = px(TOTAL_WIDTH);
  const int plotWidth = w - plotX - padding - totalWidth - padding;
  const int top = padding + textHeight + padding / 2;
  const int bottom = h - padding;

  // The slowest frame and the late frames of the last minute
  float slowestMs = 0.0f;
  uint32_t slowestColor = COLOR_TEXT;
  int late = 0;
  for (const Sample& sample : m_drawHistory)
  {
    late += sample.late;
    if (sample.maxMs > slowestMs)
    {
      slowestMs = sample.maxMs;
      slowestColor = BudgetColor(sample.maxMs, sample.budgetMs);
    }
  }
  text(padding, padding, StringUtils::Format("max {:.0f} ms", slowestMs), slowestColor);
  const std::string lateText = StringUtils::Format("late {}", late);
  text(w - padding - textWidth(lateText), padding, lateText, late > 0 ? COLOR_HIGH : COLOR_TEXT);

  fill(plotX, top, plotX + plotWidth, bottom, COLOR_TRACK);

  // The scale ends at twice the frame budget, so the budget is in the middle
  const float rangeMs = 2 * m_drawBudgetMs;
  const auto toY = [&](float ms, int rangeTop)
  {
    return bottom - static_cast<int>(
                        std::lround((bottom - rangeTop) * std::clamp(ms / rangeMs, 0.0f, 1.0f)));
  };
  // Newest sample at the right edge, interpolated between seconds like the CPU history
  const auto sampleX = [&](size_t index)
  {
    return static_cast<int>(
        std::lround(static_cast<float>(index + HISTORY_SAMPLES - m_drawHistory.size()) *
                    (plotWidth - 1) / static_cast<float>(HISTORY_SAMPLES - 1)));
  };
  const auto at = [&](float position, float Sample::* value)
  {
    const auto index = std::min(static_cast<size_t>(position), m_drawHistory.size() - 1);
    const float fraction = position - static_cast<float>(index);
    const float from = m_drawHistory[index].*value;
    return index + 1 < m_drawHistory.size()
               ? from + (m_drawHistory[index + 1].*value - from) * fraction
               : from;
  };
  int prevY = -1;
  int prevGpuY = -1;
  for (int x = 0; x < plotWidth; ++x)
  {
    const float position = static_cast<float>(x) * (HISTORY_SAMPLES - 1) /
                               static_cast<float>(std::max(plotWidth - 1, 1)) -
                           static_cast<float>(HISTORY_SAMPLES - m_drawHistory.size());
    if (position < 0.0f)
      continue;
    const float average = at(position, &Sample::averageMs);
    const int y = toY(average, top);
    const uint32_t color = BudgetColor(average, at(position, &Sample::budgetMs));
    // The slowest frame of each second as a light band above the average
    fill(plotX + x, toY(at(position, &Sample::maxMs), top), plotX + x + 1, y, COLOR_MAX);
    fill(plotX + x, y, plotX + x + 1, bottom, (COLOR_LOW & 0x00FFFFFF) | 0x5A000000);
    const int fromY = prevY < 0 ? y : prevY;
    fill(plotX + x, std::min(fromY, y), plotX + x + 1, std::max(fromY, y) + px(2.0f), color);
    prevY = y;

    const float gpu = at(position, &Sample::gpuMs);
    if (gpu >= 0.0f)
    {
      const int gpuY = toY(gpu, top);
      const int fromGpuY = prevGpuY < 0 ? gpuY : prevGpuY;
      fill(plotX + x, std::min(fromGpuY, gpuY), plotX + x + 1, std::max(fromGpuY, gpuY) + px(2.0f),
           COLOR_GPU);
      prevGpuY = gpuY;
    }
    else
      prevGpuY = -1;
  }

  // Events as lines through the second they happened in
  for (size_t i = 0; i < m_drawHistory.size(); ++i)
  {
    if (m_drawHistory[i].events)
    {
      const int x = plotX + sampleX(i);
      fill(x, top, x + std::max(1, px(2.0f)), bottom,
           KODI::DEBUG_EVENTS::Color(m_drawHistory[i].events));
    }
  }

  dashedLine(plotX, plotX + plotWidth, toY(m_drawBudgetMs, top));
  // The budget in ms above its line, at the left where the oldest samples are
  const std::string budget = StringUtils::Format("{:.1f}", m_drawBudgetMs);
  text(plotX + font, toY(m_drawBudgetMs, top) - textHeight - font, budget);

  // A red dot where the slowest frame of a second missed the budget, i.e. a frame was dropped
  const int dot = std::max(2, px(3.0f));
  for (size_t i = 0; i < m_drawHistory.size(); ++i)
  {
    if (m_drawHistory[i].overBudget == 0)
      continue;
    // Kept inside the plot, also for frames beyond the top of the scale
    const int x = std::clamp(plotX + sampleX(i), plotX + dot, plotX + plotWidth - dot);
    const int y = std::clamp(toY(m_drawHistory[i].maxMs, top), top + dot, bottom - dot);
    fill(x - dot, y - dot, x + dot, y + dot, COLOR_HIGH);
  }

  // How busy the last second was, like the CPU total: the GPU where it can be timed, otherwise
  // the render thread
  const int x = plotX + plotWidth + padding;
  const int barTop = top + textHeight + font;
  const Sample& last = m_drawHistory.back();
  const float percent = last.gpuPercent >= 0.0f ? last.gpuPercent : last.busyPercent;
  if (percent < 0.0f)
    return;
  const int currentTop =
      bottom -
      static_cast<int>(std::lround((bottom - barTop) * std::clamp(percent / 100, 0.0f, 1.0f)));
  fill(x, barTop, x + totalWidth, bottom, COLOR_TRACK);
  fill(x, currentTop, x + totalWidth, bottom, BudgetColor(percent, 100.0f));
  outline(x, currentTop, x + totalWidth, bottom);
  const std::string value = StringUtils::Format("{:.0f}%", percent);
  text(x + (totalWidth - textWidth(value)) / 2, std::max(currentTop - textHeight - font, top),
       value);
}
