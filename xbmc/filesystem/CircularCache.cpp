/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CircularCache.h"

#include "threads/SystemClock.h"
#include "utils/log.h"

#include <algorithm>
#include <mutex>
#include <string.h>

using namespace XFILE;
using namespace std::chrono_literals;

namespace
{
constexpr int64_t FILL_THROUGH_FLOOR = 100000;
// The scaled window is what the source delivers in one step at the rate given to SetWriteRate().
constexpr auto FILL_THROUGH_STEP = 250ms;
constexpr auto FILL_THROUGH_FLOOR_TIMEOUT = 5s;
constexpr auto FILL_THROUGH_SCALED_TIMEOUT = 1s;
} // namespace

CCircularCache::CCircularCache(size_t front, size_t back)
  : CCacheStrategy(),
    m_buf(NULL),
    m_size(front + back),
    m_size_back(back)
#ifdef TARGET_WINDOWS
    ,
    m_handle(NULL)
#endif
{
}

CCircularCache::~CCircularCache()
{
  Close();
}

int CCircularCache::Open()
{
#ifdef TARGET_WINDOWS
  m_handle = CreateFileMapping(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, m_size, NULL);
  if(m_handle == NULL)
    return CACHE_RC_ERROR;
  m_buf = (uint8_t*)MapViewOfFile(m_handle, FILE_MAP_ALL_ACCESS, 0, 0, 0);
#else
  m_buf = new uint8_t[m_size];
#endif
  if (m_buf == NULL)
    return CACHE_RC_ERROR;
  m_beg = 0;
  m_end = 0;
  m_cur = 0;
  m_curValid = true;
  return CACHE_RC_OK;
}

void CCircularCache::Close()
{
#ifdef TARGET_WINDOWS
  if (m_buf != NULL)
    UnmapViewOfFile(m_buf);
  if (m_handle != NULL)
    CloseHandle(m_handle);
  m_handle = NULL;
#else
  delete[] m_buf;
#endif
  m_buf = NULL;
}

size_t CCircularCache::GetMaxWriteSize(const size_t& iRequestSize)
{
  std::unique_lock lock(m_sync);

  size_t back  = (size_t)(m_cur - m_beg); // Backbuffer size
  size_t front = (size_t)(m_end - m_cur); // Frontbuffer size
  size_t limit = m_size - std::min(back, m_size_back) - front;

  // Never return more than limit and size requested by caller
  return std::min(iRequestSize, limit);
}

/**
 * Function will write to m_buf at m_end % m_size location
 * it will write at maximum m_size, but it will only write
 * as much it can without wrapping around in the buffer
 *
 * It will always leave m_size_back of the backbuffer intact
 * but if the back buffer is less than that, that space is
 * usable to write.
 *
 * If back buffer is filled to an larger extent than
 * m_size_back, it will allow it to be overwritten
 * until only m_size_back data remains.
 *
 * The following always apply:
 *  * m_end <= m_cur <= m_end
 *  * m_end - m_beg <= m_size
 *
 * Multiple calls may be needed to fill buffer completely.
 */
int CCircularCache::WriteToCache(const char *buf, size_t len)
{
  std::unique_lock lock(m_sync);

  // where are we in the buffer
  size_t pos   = m_end % m_size;
  size_t back  = (size_t)(m_cur - m_beg);
  size_t front = (size_t)(m_end - m_cur);

  size_t limit = m_size - std::min(back, m_size_back) - front;
  size_t wrap  = m_size - pos;

  // limit by max forward size
  if(len > limit)
    len = limit;

  // limit to wrap point
  if(len > wrap)
    len = wrap;

  if(len == 0)
    return 0;

  if (m_buf == NULL)
    return 0;

  // write the data
  memcpy(m_buf + pos, buf, len);
  m_end += len;

  // drop history that was overwritten
  if(m_end - m_beg > (int64_t)m_size)
    m_beg = m_end - m_size;

  m_written.Set();

  return len;
}

/**
 * Reads data from cache. Will only read up till
 * the buffer wrap point. So multiple calls
 * may be needed to empty the whole cache
 */
int CCircularCache::ReadFromCache(char *buf, size_t len)
{
  std::unique_lock lock(m_sync);

  if (!m_curValid)
    return CACHE_RC_ERROR;

  size_t pos   = m_cur % m_size;
  size_t front = (size_t)(m_end - m_cur);
  size_t avail = std::min(m_size - pos, front);

  if(avail == 0)
  {
    if(IsEndOfInput())
      return 0;
    else
      return CACHE_RC_WOULD_BLOCK;
  }

  if(len > avail)
    len = avail;

  if(len == 0)
    return 0;

  if (m_buf == NULL)
    return 0;

  memcpy(buf, m_buf + pos, len);
  m_cur += len;

  m_space.Set();

  return len;
}

/* Wait "millis" milliseconds for "minimum" amount of data to come in.
 * Note that caller needs to make sure there's sufficient space in the forward
 * buffer for "minimum" bytes else we may block the full timeout time
 */
int64_t CCircularCache::WaitForData(uint32_t minimum, std::chrono::milliseconds timeout)
{
  std::unique_lock lock(m_sync);
  int64_t avail = m_end - m_cur;

  if (timeout == 0ms || IsEndOfInput())
    return avail;

  if(minimum > m_size - m_size_back)
    minimum = m_size - m_size_back;

  XbmcThreads::EndTime<> endtime{timeout};
  while (!IsEndOfInput() && avail < minimum && !endtime.IsTimePast() )
  {
    lock.unlock();
    m_written.Wait(50ms); // may miss the deadline. shouldn't be a problem.
    lock.lock();
    avail = m_end - m_cur;
  }

  return avail;
}

bool CCircularCache::IsReadPositionValid()
{
  std::unique_lock lock(m_sync);
  return m_curValid;
}

void CCircularCache::SetWriteRate(uint32_t rate)
{
  m_writeRate.store(rate, std::memory_order_relaxed);
}

int64_t CCircularCache::Seek(int64_t pos)
{
  std::unique_lock lock(m_sync);

  /* If the seek is a bit over what we have, wait for the data to become
   * available: filling the gap contiguously avoids a (heavy) seek on the
   * source and keeps the cached window intact. Cap by writable space so an
   * unfillable gap fails immediately instead of timing out.
   */
  const int64_t writeRate = m_writeRate.load(std::memory_order_relaxed);
  const int64_t scaledGap = writeRate * FILL_THROUGH_STEP.count() / 1000;
  const int64_t writableSpace =
      m_size >= m_size_back ? static_cast<int64_t>(m_size - m_size_back) : 0;
  const int64_t maxFillGap = std::min(writableSpace, std::max(FILL_THROUGH_FLOOR, scaledGap));
  if (pos > m_end && pos - m_end < maxFillGap)
  {
    /* Advance m_cur only as far as needed to give the writer writable space
     * up to pos, leaving as much back buffer protected as possible. Also keep
     * pos - m_cur within the 32-bit target WaitForData takes.
     */
    const int64_t originalCur = m_cur;
    const int64_t minCurForSpace = pos - std::min<int64_t>(writableSpace, UINT32_MAX);
    if (minCurForSpace > m_cur)
      m_cur = minCurForSpace;

    const auto waitAvail = static_cast<uint32_t>(pos - m_cur);
    const int64_t startEnd = m_end;
    const bool scaled = pos - m_end >= FILL_THROUGH_FLOOR;

    lock.unlock();
    if (!scaled)
    {
      WaitForData(waitAvail, FILL_THROUGH_FLOOR_TIMEOUT);
    }
    else
    {
      /* Check the pace after every step and give up once the bytes still
       * missing exceed what the remaining steps can deliver at the rate of
       * the last step alone: when the rate estimate exceeds the true link
       * rate the gap is not fillable in practice, and a fill falling behind
       * then costs a step instead of the full timeout. Measuring each step
       * on its own keeps an initial burst from network buffers from passing
       * the check for a fill that cannot sustain the pace.
       */
      int64_t lastEnd = startEnd;
      std::chrono::milliseconds remaining = FILL_THROUGH_SCALED_TIMEOUT;
      bool onTrack = true;
      while (onTrack && remaining >= FILL_THROUGH_STEP)
      {
        WaitForData(waitAvail, FILL_THROUGH_STEP);
        remaining -= FILL_THROUGH_STEP;
        lock.lock();
        const int64_t end = m_end;
        lock.unlock();
        if (pos <= end)
          break;
        const int64_t delivered = end - lastEnd;
        lastEnd = end;
        onTrack = pos - end <= delivered * (remaining / FILL_THROUGH_STEP);
      }
    }
    lock.lock();

    if (pos < m_beg || pos > m_end)
    {
      CLog::Log(LOGDEBUG,
                "CCircularCache::{} - ({}) Wait for data failed for pos {}, ended up at {}",
                __FUNCTION__, fmt::ptr(this), pos, m_end);

      /* Restore the read position so callers that cannot reseek the source
       * keep reading correct data. If the buffer wrapped past it the bytes
       * are gone; clamp m_cur to preserve buffer invariants and fail reads
       * until a valid seek or reset.
       */
      if (originalCur < m_beg)
      {
        m_cur = m_beg;
        m_curValid = false;
      }
      else
      {
        m_cur = originalCur;
      }
      return CACHE_RC_ERROR;
    }
  }

  if (pos >= m_beg && pos <= m_end)
  {
    m_cur = pos;
    m_curValid = true;
    return pos;
  }

  return CACHE_RC_ERROR;
}

bool CCircularCache::Reset(int64_t pos)
{
  std::unique_lock lock(m_sync);
  m_curValid = true;
  if (IsCachedPosition(pos))
  {
    m_cur = pos;
    return false;
  }
  m_end = pos;
  m_beg = pos;
  m_cur = pos;

  return true;
}

int64_t CCircularCache::CachedDataEndPosIfSeekTo(int64_t iFilePosition)
{
  std::unique_lock lock(m_sync);
  if (IsCachedPosition(iFilePosition))
    return m_end;
  return iFilePosition;
}

int64_t CCircularCache::CachedDataStartPos()
{
  std::unique_lock lock(m_sync);
  return m_beg;
}

int64_t CCircularCache::CachedDataEndPos()
{
  std::unique_lock lock(m_sync);
  return m_end;
}

bool CCircularCache::IsCachedPosition(int64_t iFilePosition)
{
  std::unique_lock lock(m_sync);
  return iFilePosition >= m_beg && iFilePosition <= m_end;
}

CCacheStrategy *CCircularCache::CreateNew()
{
  return new CCircularCache(m_size - m_size_back, m_size_back);
}

