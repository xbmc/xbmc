/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugFrameTime.h"

#include "DebugEvents.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <vector>

#if defined(TARGET_POSIX)
#include <time.h>
#endif

#if defined(TARGET_ANDROID)
#include "ServiceBroker.h"
#include "rendering/RenderSystem.h"
#include "utils/log.h"

#include "system_gl.h"

#include <EGL/egl.h>
#endif

using namespace KODI::DEBUG_FRAME_TIME;

namespace
{
std::atomic<bool> g_enabled{false};
bool g_inFrame = false;
// Recording, independent of g_enabled
bool g_recording = false;
bool g_inRecord = false;
FrameRecord g_record;
std::chrono::nanoseconds g_recordCpuStart{0};
std::chrono::steady_clock::time_point g_lastBegin;
std::chrono::steady_clock::time_point g_lastFlip;
std::chrono::nanoseconds g_lastFlipCpu{0};
std::chrono::steady_clock::time_point g_processEnd;
std::chrono::steady_clock::time_point g_frameMoveEnd;
std::vector<FrameRecord> g_recorded;
// Frames that are not taken are dropped beyond this, about ten seconds at 60 Hz
constexpr size_t MAX_RECORDED = 600;
std::chrono::steady_clock::time_point g_frameStart;
std::chrono::steady_clock::time_point g_lastFrameStart; //!< unset while not enabled
// A refresh rate switch takes the display a moment, which isn't counted as late frames
constexpr auto LATE_SETTLE_TIME = std::chrono::seconds(2);
std::atomic<bool> g_budgetChanged{false};
std::chrono::steady_clock::time_point g_lateSettled;
std::chrono::nanoseconds g_frameCpuStart{0};
Stats g_stats;
std::atomic<float> g_budgetMs{0.0f};
double g_sumMs = 0.0;
double g_cpuSumMs = 0.0;

#if defined(TARGET_ANDROID)
// GL_EXT_disjoint_timer_query, looked up at runtime as not all drivers have it
constexpr GLenum TIME_ELAPSED = 0x88BF;
constexpr GLenum QUERY_RESULT = 0x8866;
constexpr GLenum QUERY_RESULT_AVAILABLE = 0x8867;
constexpr GLenum GPU_DISJOINT = 0x8FBB;

using GenQueries = void(GL_APIENTRYP)(GLsizei, GLuint*);
using DeleteQueries = void(GL_APIENTRYP)(GLsizei, const GLuint*);
using BeginQuery = void(GL_APIENTRYP)(GLenum, GLuint);
using EndQuery = void(GL_APIENTRYP)(GLenum);
using GetQueryObjectuiv = void(GL_APIENTRYP)(GLuint, GLenum, GLuint*);
using GetQueryObjectui64v = void(GL_APIENTRYP)(GLuint, GLenum, GLuint64*);

struct GpuTimer
{
  bool checked = false;
  GenQueries genQueries = nullptr;
  DeleteQueries deleteQueries = nullptr;
  BeginQuery beginQuery = nullptr;
  EndQuery endQuery = nullptr;
  GetQueryObjectuiv getQueryObjectuiv = nullptr;
  GetQueryObjectui64v getQueryObjectui64v = nullptr;

  // The GPU finishes a frame a few frames later, so keep several queries in flight
  std::array<GLuint, 4> queries{};
  std::array<bool, 4> pending{};
  size_t current = 0;
  bool created = false;
  bool running = false;
  double sumMs = 0.0;
  int count = 0;
  // For the log when the queries are freed
  int totalResults = 0;
  int totalDisjoint = 0;
  int totalSkipped = 0;

  bool Available()
  {
    if (!checked)
    {
      checked = true;
      const auto renderSystem = CServiceBroker::GetRenderSystem();
      if (renderSystem && renderSystem->IsExtSupported("GL_EXT_disjoint_timer_query"))
      {
        genQueries = reinterpret_cast<GenQueries>(eglGetProcAddress("glGenQueriesEXT"));
        deleteQueries = reinterpret_cast<DeleteQueries>(eglGetProcAddress("glDeleteQueriesEXT"));
        beginQuery = reinterpret_cast<BeginQuery>(eglGetProcAddress("glBeginQueryEXT"));
        endQuery = reinterpret_cast<EndQuery>(eglGetProcAddress("glEndQueryEXT"));
        getQueryObjectuiv =
            reinterpret_cast<GetQueryObjectuiv>(eglGetProcAddress("glGetQueryObjectuivEXT"));
        getQueryObjectui64v =
            reinterpret_cast<GetQueryObjectui64v>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
        CLog::Log(LOGINFO,
                  "DebugFrameTime: GPU timer functions: gen {} delete {} begin {} end {} get {} "
                  "get64 {}",
                  genQueries != nullptr, deleteQueries != nullptr, beginQuery != nullptr,
                  endQuery != nullptr, getQueryObjectuiv != nullptr,
                  getQueryObjectui64v != nullptr);
      }
      else
        CLog::Log(LOGINFO, "DebugFrameTime: no GL_EXT_disjoint_timer_query, no GPU time");
    }
    return genQueries && deleteQueries && beginQuery && endQuery && getQueryObjectuiv;
  }

  void Collect()
  {
    GLint disjoint = 0;
    glGetIntegerv(GPU_DISJOINT, &disjoint);
    for (size_t i = 0; i < queries.size(); ++i)
    {
      if (!pending[i])
        continue;
      GLuint available = 0;
      getQueryObjectuiv(queries[i], QUERY_RESULT_AVAILABLE, &available);
      if (!available)
        continue;
      uint64_t ns = 0;
      if (getQueryObjectui64v)
      {
        GLuint64 ns64 = 0;
        getQueryObjectui64v(queries[i], QUERY_RESULT, &ns64);
        ns = static_cast<uint64_t>(ns64);
      }
      else
      {
        GLuint ns32 = 0;
        getQueryObjectuiv(queries[i], QUERY_RESULT, &ns32);
        ns = ns32;
      }
      pending[i] = false;
      // Mali reports a disjoint event for nearly every frame, probably for its clock changes, so
      // results are only dropped if they can't be a frame's time
      if (disjoint)
        ++totalDisjoint;
      if (ns > 1000000000)
        continue;
      sumMs += static_cast<double>(ns) / 1e6;
      ++count;
      ++totalResults;
    }
  }

  void Begin()
  {
    if (!Available())
      return;
    if (!created)
    {
      genQueries(static_cast<GLsizei>(queries.size()), queries.data());
      created = true;
    }
    Collect();
    // Skip this frame if the GPU is still busy with the frame that used this query
    if (pending[current])
    {
      ++totalSkipped;
      return;
    }
    beginQuery(TIME_ELAPSED, queries[current]);
    running = true;
  }

  void End()
  {
    if (!running)
      return;
    endQuery(TIME_ELAPSED);
    running = false;
    pending[current] = true;
    current = (current + 1) % queries.size();
  }

  void Free()
  {
    if (created)
      CLog::Log(LOGINFO,
                "DebugFrameTime: GPU timer: {} results, {} with a disjoint event, {} frames "
                "skipped while the GPU was behind",
                totalResults, totalDisjoint, totalSkipped);
    totalResults = 0;
    totalDisjoint = 0;
    totalSkipped = 0;
    if (created)
      deleteQueries(static_cast<GLsizei>(queries.size()), queries.data());
    created = false;
    running = false;
    pending.fill(false);
    current = 0;
    sumMs = 0.0;
    count = 0;
  }
};
GpuTimer g_gpu;
std::atomic<bool> g_freeGpu{false};
#endif
} // namespace

void KODI::DEBUG_FRAME_TIME::SetEnabled(bool enabled)
{
  const bool wasEnabled = g_enabled.exchange(enabled, std::memory_order_relaxed);
#if defined(TARGET_ANDROID)
  // Freed in the next BeginFrame, as this may not be called with a current GL context
  if (wasEnabled && !enabled)
    g_freeGpu.store(true, std::memory_order_release);
#else
  (void)wasEnabled;
#endif
}

void KODI::DEBUG_FRAME_TIME::SetRecording(bool recording)
{
  g_recording = recording;
  g_inRecord = false;
  g_lastBegin = {};
  g_lastFlip = {};
  if (!recording)
    g_recorded = std::vector<FrameRecord>();
}

FrameRecord* KODI::DEBUG_FRAME_TIME::Recording()
{
  return g_inRecord ? &g_record : nullptr;
}

void KODI::DEBUG_FRAME_TIME::MarkGui()
{
  if (g_inRecord)
    g_record.gui = std::chrono::steady_clock::now() - g_record.begin;
}

void KODI::DEBUG_FRAME_TIME::MarkLayer()
{
  if (g_inRecord)
    g_record.layer = std::chrono::steady_clock::now() - g_record.begin - g_record.gui;
}

void KODI::DEBUG_FRAME_TIME::AfterFlip()
{
  if (!g_inRecord)
    return;
  g_inRecord = false;
  g_record.swap = std::chrono::steady_clock::now() - g_record.begin - g_record.work;
  g_lastFlip = std::chrono::steady_clock::now();
  g_lastFlipCpu = ThreadCpuTime();
  g_record.cpu = g_lastFlipCpu - g_recordCpuStart;
  if (g_recorded.size() >= MAX_RECORDED)
    g_recorded.erase(g_recorded.begin());
  g_recorded.push_back(g_record);
}

void KODI::DEBUG_FRAME_TIME::MarkProcess()
{
  if (g_recording)
    g_processEnd = std::chrono::steady_clock::now();
}

void KODI::DEBUG_FRAME_TIME::MarkFrameMove()
{
  if (g_recording)
    g_frameMoveEnd = std::chrono::steady_clock::now();
}

std::vector<FrameRecord> KODI::DEBUG_FRAME_TIME::TakeRecorded()
{
  std::vector<FrameRecord> recorded;
  recorded.swap(g_recorded);
  return recorded;
}

void KODI::DEBUG_FRAME_TIME::BeginFrame()
{
#if defined(TARGET_ANDROID)
  if (g_freeGpu.exchange(false, std::memory_order_acquire))
    g_gpu.Free();
#endif
  if (g_recording)
  {
    g_record = {};
    g_record.begin = std::chrono::steady_clock::now();
    if (g_lastBegin != std::chrono::steady_clock::time_point{})
      g_record.interval = g_record.begin - g_lastBegin;
    g_lastBegin = g_record.begin;
    g_recordCpuStart = ThreadCpuTime();
    // Only if this loop iteration marked both since the last flip, i.e. not after one that
    // rendered nothing
    if (g_lastFlip != std::chrono::steady_clock::time_point{} && g_processEnd >= g_lastFlip &&
        g_frameMoveEnd >= g_processEnd)
    {
      g_record.process = g_processEnd - g_lastFlip;
      g_record.frameMove = g_frameMoveEnd - g_processEnd;
      g_record.beginRender = g_record.begin - g_frameMoveEnd;
      g_record.betweenCpu = g_recordCpuStart - g_lastFlipCpu;
    }
    g_inRecord = true;
  }
  if (!g_enabled.load(std::memory_order_relaxed))
  {
    g_lastFrameStart = {};
    return;
  }

  g_inFrame = true;
  g_frameStart = std::chrono::steady_clock::now();
  if (g_budgetChanged.exchange(false, std::memory_order_relaxed))
    g_lateSettled = g_frameStart + LATE_SETTLE_TIME;
  const float budgetMs = g_budgetMs.load(std::memory_order_relaxed);
  if (budgetMs > 0.0f && g_frameStart >= g_lateSettled &&
      g_lastFrameStart != std::chrono::steady_clock::time_point{} &&
      std::chrono::duration<float, std::milli>(g_frameStart - g_lastFrameStart).count() >
          1.5f * budgetMs)
    ++g_stats.late;
  g_lastFrameStart = g_frameStart;
  g_frameCpuStart = ThreadCpuTime();
#if defined(TARGET_ANDROID)
  g_gpu.Begin();
#endif
}

void KODI::DEBUG_FRAME_TIME::EndFrame()
{
  if (g_inRecord)
    g_record.work = std::chrono::steady_clock::now() - g_record.begin;
  if (!g_inFrame)
    return;
  g_inFrame = false;

#if defined(TARGET_ANDROID)
  g_gpu.End();
#endif
  const float ms =
      std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - g_frameStart)
          .count();
  ++g_stats.frames;
  g_sumMs += static_cast<double>(ms);
  const float cpuMs =
      std::chrono::duration<float, std::milli>(ThreadCpuTime() - g_frameCpuStart).count();
  g_cpuSumMs += static_cast<double>(cpuMs);
  g_stats.maxMs = std::max(g_stats.maxMs, ms);
  g_stats.maxCpuMs = std::max(g_stats.maxCpuMs, cpuMs);
  const float budgetMs = g_budgetMs.load(std::memory_order_relaxed);
  if (budgetMs > 0.0f && (HAS_THREAD_CPU_TIME ? cpuMs : ms) > budgetMs)
    ++g_stats.overBudget;
}

void KODI::DEBUG_FRAME_TIME::SetBudget(float ms)
{
  if (g_budgetMs.exchange(ms, std::memory_order_relaxed) == ms)
    return;
  g_budgetChanged.store(true, std::memory_order_relaxed);
  KODI::DEBUG_EVENTS::Raise(KODI::DEBUG_EVENTS::REFRESH);
}

Stats KODI::DEBUG_FRAME_TIME::Take()
{
  Stats stats = g_stats;
  if (stats.frames > 0)
  {
    stats.averageMs = static_cast<float>(g_sumMs / stats.frames);
    stats.cpuMs = static_cast<float>(g_cpuSumMs / stats.frames);
  }
#if defined(TARGET_ANDROID)
  if (g_gpu.count > 0)
    stats.gpuMs = static_cast<float>(g_gpu.sumMs / g_gpu.count);
  g_gpu.sumMs = 0.0;
  g_gpu.count = 0;
#endif
  g_stats = {};
  g_sumMs = 0.0;
  g_cpuSumMs = 0.0;
  return stats;
}

std::chrono::nanoseconds KODI::DEBUG_FRAME_TIME::ThreadCpuTime()
{
#if defined(TARGET_POSIX)
  timespec time{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0)
    return std::chrono::seconds(time.tv_sec) + std::chrono::nanoseconds(time.tv_nsec);
#endif
  return {};
}
