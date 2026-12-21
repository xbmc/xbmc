/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileCache.h"

#include "CircularCache.h"
#include "File.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Thread.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <mutex>

#if !defined(TARGET_WINDOWS)
#include "platform/posix/ConvUtils.h"
#endif

#include <algorithm>
#include <cassert>
#include <inttypes.h>
#include <memory>
#include <stdexcept>

#ifdef TARGET_POSIX
#include "platform/posix/ConvUtils.h"
#endif

using namespace XFILE;

namespace
{
class CFileCacheSource final : public IFileCacheSource
{
public:
  bool Open(const CURL& url, unsigned int flags) override { return m_file.Open(url.Get(), flags); }
  void Close() override { m_file.Close(); }
  ssize_t Read(void* buffer, size_t size) override { return m_file.Read(buffer, size); }
  int64_t Seek(int64_t position, int whence) override { return m_file.Seek(position, whence); }
  int64_t GetLength() override { return m_file.GetLength(); }
  int GetChunkSize() override { return m_file.GetChunkSize(); }
  int IoControl(IOControl request, void* param) override
  {
    return m_file.IoControl(request, param);
  }
  IFile* GetImplementation() override { return m_file.GetImplementation(); }

private:
  CFile m_file;
};
} // namespace

class CWriteRate
{
public:
  CWriteRate() : m_stamp(std::chrono::steady_clock::now()), m_time(std::chrono::milliseconds(0))
  {
    m_pos   = 0;
    m_size = 0;
  }

  void Reset(int64_t pos, bool bResetAll = true)
  {
    m_stamp = std::chrono::steady_clock::now();
    m_pos   = pos;

    if (bResetAll)
    {
      m_size  = 0;
      m_time = std::chrono::milliseconds(0);
    }
  }

  uint32_t Rate(int64_t pos, uint32_t time_bias = 0)
  {
    auto ts = std::chrono::steady_clock::now();

    m_size += (pos - m_pos);
    m_time += std::chrono::duration_cast<std::chrono::milliseconds>(ts - m_stamp);
    m_pos = pos;
    m_stamp = ts;

    if (m_time == std::chrono::milliseconds(0))
      return 0;

    return static_cast<uint32_t>(1000 * (m_size / (m_time.count() + time_bias)));
  }

private:
  std::chrono::time_point<std::chrono::steady_clock> m_stamp;
  int64_t  m_pos;
  std::chrono::milliseconds m_time;
  int64_t  m_size;
};

// Measures throughput while inside source Read() calls. Only reads made before
// the worker first pauses count: while the cache is throttled or full, a network
// source keeps receiving into libcurl and socket buffers, so later reads would
// show the speed of those buffers instead of the link.
class CSourceReadRate
{
public:
  void Reset()
  {
    m_bytes = 0;
    m_elapsed = std::chrono::microseconds::zero();
  }

  uint32_t AddSample(int64_t bytes, std::chrono::microseconds elapsed)
  {
    if (bytes <= 0 || elapsed.count() <= 0)
      return 0;

    if (m_elapsed >= 1s)
    {
      m_bytes /= 2;
      m_elapsed /= 2;
    }

    m_bytes += bytes;
    m_elapsed += elapsed;
    // Bias by 250 ms (matching the fill-through budget) so a tiny buffered
    // read cannot make a slow source look fast enough to trigger fill-through.
    constexpr auto timeBias = 250ms;
    const auto biasedUs = (m_elapsed + timeBias).count();
    const double bytesPerSec = (static_cast<double>(m_bytes) * 1000000.0) / biasedUs;
    return static_cast<uint32_t>(std::min(static_cast<double>(UINT32_MAX), bytesPerSec));
  }

private:
  int64_t m_bytes{0};
  std::chrono::microseconds m_elapsed{0};
};

CFileCache::CFileCache(const unsigned int flags)
  : CFileCache(flags, std::make_unique<CFileCacheSource>())
{
}

CFileCache::CFileCache(unsigned int flags, std::unique_ptr<IFileCacheSource> source)
  : CThread("FileCache"),
    m_source(std::move(source)),
    m_fileSize(0),
    m_flags(flags)
{
  if (!m_source)
    throw std::invalid_argument("FileCache source must not be null");
}

CFileCache::~CFileCache()
{
  Close();
}

IFile *CFileCache::GetFileImp()
{
  return m_source->GetImplementation();
}

bool CFileCache::Open(const CURL& url)
{
  Close();

  std::unique_lock lock(m_sync);

  m_sourcePath = url.GetRedacted();

  CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> opening", __FUNCTION__, m_sourcePath);

  // Opening the source file.
  // The READ_NO_CACHE and READ_NO_BUFFER flags are required to avoid create other instances of
  // FileCache or StreamBuffer since CFile::Open is called again in loop
  if (!m_source->Open(url, READ_NO_CACHE | READ_TRUNCATED | READ_NO_BUFFER))
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }

  m_bReadError = false;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return false;

  const size_t cacheMemSize =
      static_cast<size_t>(std::max(0, settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE))) *
      1024 * 1024;

  m_source->IoControl(IOControl::SET_CACHE, this);

  bool retry = false;
  m_source->IoControl(IOControl::SET_RETRY, &retry); // We already handle retrying ourselves

  // check if source can seek
  m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, NULL);

  // Reseeking an SMB or NFS file costs one round trip, less than waiting for a larger gap to fill
  m_scaleFillThrough = URIUtils::IsInternetStream(url, true);

  // Determine the best chunk size we can use
  m_chunkSize = CFile::DetermineChunkSize(m_source->GetChunkSize(),
                                          settings->GetInt(CSettings::SETTING_FILECACHE_CHUNKSIZE));
  CLog::Log(LOGDEBUG,
            "CFileCache::{} - <{}> source chunk size is {}, setting cache chunk size to {}",
            __FUNCTION__, m_sourcePath, m_source->GetChunkSize(), m_chunkSize);

  m_fileSize = m_source->GetLength();

  if (!m_pCache)
  {
    if (cacheMemSize == 0)
    {
      // Use cache on disk
      m_pCache = std::make_unique<CSimpleFileCache>();
      m_forwardCacheSize = 0;
      m_maxForward = m_fileSize;
    }
    else
    {
      size_t cacheSize;
      if (m_fileSize > 0 && m_fileSize < static_cast<int64_t>(cacheMemSize) &&
          !(m_flags & READ_AUDIO_VIDEO))
      {
        // Cap cache size by filesize, but not for audio/video files as those may grow.
        // We don't need to take into account READ_MULTI_STREAM here as that's only used for audio/video
        cacheSize = m_fileSize;

        // Cap chunk size by cache size
        if (m_chunkSize > cacheSize)
          m_chunkSize = cacheSize;
      }
      else
      {
        cacheSize = cacheMemSize;

        // NOTE: READ_MULTI_STREAM is only used with READ_AUDIO_VIDEO
        if (m_flags & READ_MULTI_STREAM)
        {
          // READ_MULTI_STREAM requires double buffering, so use half the amount of memory for each buffer
          cacheSize /= 2;
        }

        // Make sure cache can at least hold 2 chunks
        if (cacheSize < m_chunkSize * 2)
          cacheSize = m_chunkSize * 2;
      }

      if (m_flags & READ_MULTI_STREAM)
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> using double memory cache each sized {} bytes",
                  __FUNCTION__, m_sourcePath, cacheSize);
      else
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> using single memory cache sized {} bytes",
                  __FUNCTION__, m_sourcePath, cacheSize);

      const size_t back = cacheSize / 4;
      const size_t front = cacheSize - back;

      m_pCache = std::make_unique<CCircularCache>(front, back);
      m_forwardCacheSize = front;
      m_maxForward = m_forwardCacheSize;
    }

    if (m_flags & READ_MULTI_STREAM)
    {
      // If READ_MULTI_STREAM flag is set: Double buffering is required
      m_pCache = std::make_unique<CDoubleCache>(m_pCache.release());
    }
  }

  // open cache strategy
  if (!m_pCache || m_pCache->Open() != CACHE_RC_OK)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open cache", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }

  m_readPos = 0;
  m_writePos = 0;
  m_writeRate = 1024 * 1024;
  m_writeRateActual = 0;
  m_sourceRate = 0;
  m_reseekMs = 0;
  m_writeRateLowSpeed = 0;
  m_bFilling = true;
  m_sourcePositionValid = true;
  m_fillThrough = false;
  m_seekEvent.Reset();
  m_seekEnded.Reset();

  CThread::Create(false);

  return true;
}

void CFileCache::Process()
{
  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy", __FUNCTION__,
              m_sourcePath);
    return;
  }

  // create our read buffer
  std::unique_ptr<char[]> buffer(new char[m_chunkSize]);
  if (buffer == nullptr)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to allocate read buffer", __FUNCTION__,
              m_sourcePath);
    return;
  }

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return;

  float readFactor = settings->GetInt(CSettings::SETTING_FILECACHE_READFACTOR) / 100.0f;

  const bool useAdaptativeReadFactor = (readFactor < 1.0f);

  CWriteRate limiter;
  CWriteRate average;
  CSourceReadRate sourceRate;
  // The source buffers data while the worker pauses, so later reads do not show the link speed
  bool paused = false;

  // A source read failure no later read has recovered from, so the end of
  // input can record it rather than end of file
  bool sourceReadFailed = false;
  int failedReads = 0;

  while (!m_bStop)
  {
    bool seekRequested = false;
    if (m_sourcePositionValid)
    {
      m_fileSize = m_source->GetLength();
      seekRequested = m_seekEvent.Wait(0ms);
    }
    else
    {
      if (!m_seekEvent.Wait() || m_bStop)
        break;
      seekRequested = true;
    }

    // check for seek events
    if (seekRequested)
    {
      const int64_t cacheMaxPos = m_pCache->CachedDataEndPosIfSeekTo(m_seekPos);
      const bool cacheReachEOF = m_fileSize > 0 && cacheMaxPos == m_fileSize;

      bool sourceSeekFailed = false;
      if (!cacheReachEOF || !m_sourcePositionValid)
      {
        const auto seekStart = std::chrono::steady_clock::now();
        const int64_t sourceSeekResult = m_source->Seek(cacheMaxPos, SEEK_SET);
        const DWORD sourceSeekError = GetLastError();
        const auto seekTime = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - seekStart);
        if (sourceSeekResult == cacheMaxPos && seekTime > 0ms)
          m_reseekMs = static_cast<uint32_t>(std::min<int64_t>(seekTime.count(), 250));
        if (sourceSeekResult != cacheMaxPos)
        {
          CLog::Log(LOGERROR, "CFileCache::{} - <{}> error {} seeking. Seek returned {}",
                    __FUNCTION__, m_sourcePath,
                    sourceSeekError != 0 ? sourceSeekError : static_cast<DWORD>(EIO),
                    sourceSeekResult);
          m_nSeekResult = -1;
          m_seekError = sourceSeekError != 0 ? sourceSeekError : EIO;
          m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, NULL);
          sourceSeekFailed = true;
          m_sourcePositionValid = false;

          if (m_pCache->Seek(m_readPos) != m_readPos)
          {
            const bool completeReset = m_pCache->Reset(m_readPos);
            m_writePos = m_pCache->CachedDataEndPos();
            average.Reset(m_writePos, completeReset);
            limiter.Reset(m_writePos);
            if (completeReset)
            {
              sourceRate.Reset();
              paused = false;
              m_sourceRate = 0;
              m_bFilling = true;
              m_writeRateLowSpeed = 0;
            }
          }
          m_pCache->EndOfInput();
        }
      }

      if (!sourceSeekFailed)
      {
        m_pCache->ClearEndOfInput();
        m_bReadError = false;
        sourceReadFailed = false;
        const bool bCompleteReset = m_pCache->Reset(m_seekPos);
        m_readPos = m_seekPos;
        m_writePos = m_pCache->CachedDataEndPos();
        assert(m_writePos == cacheMaxPos);
        average.Reset(m_writePos, bCompleteReset); // Can only recalculate new average from scratch after a full reset (empty cache)
        limiter.Reset(m_writePos);
        m_nSeekResult = m_seekPos;
        m_seekError = 0;
        m_sourcePositionValid = true;
        if (bCompleteReset)
        {
          CLog::Log(LOGDEBUG,
                    "CFileCache::{} - <{}> cache completely reset for seek to position {}",
                    __FUNCTION__, m_sourcePath, m_seekPos);
          sourceRate.Reset();
          paused = false;
          m_sourceRate = 0;
          m_bFilling = true;
          m_writeRateLowSpeed = 0;
        }
      }

      m_seekEnded.Set();
      if (sourceSeekFailed)
        continue;
    }

    // variable read factor based on cache level
    if (useAdaptativeReadFactor)
    {
      // cache level [0.0 - 1.0]; unknown forward capacity reads as an empty cache
      const double level =
          m_maxForward > 0
              ? std::min(1.0, static_cast<double>(m_writePos - m_readPos) / m_maxForward)
              : 0.0;
      readFactor = static_cast<float>(level * -2.5 + 4.0); // read factor [4.0x - 1.5x]
    }

    while (m_writeRate && !m_fillThrough)
    {
      if (m_writePos - m_readPos < m_writeRate * readFactor)
      {
        limiter.Reset(m_writePos);
        break;
      }

      if (limiter.Rate(m_writePos) < m_writeRate * readFactor)
        break;

      paused = true;
      if (m_seekEvent.Wait(m_processWait.load()))
      {
        if (!m_bStop)
          m_seekEvent.Set();
        break;
      }
    }

    const int64_t maxWrite = m_pCache->GetMaxWriteSize(m_chunkSize);
    int64_t maxSourceRead = m_chunkSize;
    // Cap source read size by space available between current write position and EOF
    if (m_fileSize != 0)
      maxSourceRead = std::min(maxSourceRead, m_fileSize - m_writePos);

    // While a forward seek waits to fill through, read a whole chunk into any free
    // space: the write loop below writes the rest once the seek has made room.
    const bool fillAnySpace = m_fillThrough && maxWrite > 0;

    /* Only read from source if there's enough write space in the cache
     * else we may keep disposing data and seeking back on (slow) source
     */
    if (maxWrite < maxSourceRead && !fillAnySpace)
    {
      // Wait until sufficient cache write space is available
      paused = true;
      m_pCache->GetSpaceEvent().Wait(5ms);
      continue;
    }

    ssize_t iRead = 0;
    if (maxSourceRead > 0)
    {
      const auto readStart = std::chrono::steady_clock::now();
      iRead = m_source->Read(buffer.get(), maxSourceRead);
      if (iRead < 0)
        sourceReadFailed = true;
      else if (iRead > 0)
      {
        sourceReadFailed = false;
        if (!paused)
        {
          const auto readElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - readStart);
          if (const uint32_t rate = sourceRate.AddSample(iRead, readElapsed); rate > 0)
            m_sourceRate = rate;
        }
      }
    }
    failedReads = iRead > 0 ? 0 : failedReads + 1;
    if (iRead <= 0)
    {
      // Check for actual EOF and retry as long as we still have data in our cache
      if (m_writePos < m_fileSize && m_pCache->WaitForData(0, 0ms) > 0)
      {
        CLog::Log(LOGWARNING, "CFileCache::{} - <{}> source read returned {}! Will retry",
                  __FUNCTION__, m_sourcePath, iRead);

        // The retry failed too: end the seek's wait, so that it reseeks the source
        const bool endSeekWait = m_fillThrough && m_writePos < m_fillTarget &&
                                 m_seekPossible != 0 && m_forwardCacheSize != 0 && failedReads > 1;
        if (endSeekWait)
          m_pCache->EndOfInput();

        // Wait a bit, but less while a seek waits for the data:
        for (auto waited = 0ms; waited < (m_fillThrough ? 100ms : 2000ms); waited += 100ms)
        {
          if (m_seekEvent.Wait(100ms))
          {
            if (!m_bStop)
              m_seekEvent.Set(); // hack so that later we realize seek is needed
            break;
          }
        }

        if (endSeekWait)
          m_pCache->ClearEndOfInput();

        // and retry:
        continue; // while (!m_bStop)
      }
      else
      {
        if (iRead < 0)
          CLog::Log(LOGERROR,
                    "{} - <{}> source read failed with {}!", __FUNCTION__, m_sourcePath, iRead);
        else if (m_fileSize == 0)
          CLog::Log(LOGDEBUG,
                    "CFileCache::{} - <{}> source read didn't return any data! Hit eof(?)",
                    __FUNCTION__, m_sourcePath);
        else if (m_writePos < m_fileSize)
          CLog::Log(LOGERROR,
                    "CFileCache::{} - <{}> source read didn't return any data before eof!",
                    __FUNCTION__, m_sourcePath);
        else
          CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> source read hit eof", __FUNCTION__,
                    m_sourcePath);

        m_bReadError = sourceReadFailed || (m_fileSize > 0 && m_writePos < m_fileSize);
        m_pCache->EndOfInput();

        if (!m_bStop && m_seekEvent.Wait() && !m_bStop)
        {
          m_pCache->ClearEndOfInput();
          m_bReadError = false;
          sourceReadFailed = false;
          m_seekEvent.Set(); // hack so that later we realize seek is needed
        }
        else
          break; // while (!m_bStop)
      }
    }

    int iTotalWrite = 0;
    while (!m_bStop && (iTotalWrite < iRead))
    {
      int iWrite = 0;
      iWrite = m_pCache->WriteToCache(buffer.get() + iTotalWrite, iRead - iTotalWrite);

      // write should always work. all handling of buffering and errors should be
      // done inside the cache strategy. only if unrecoverable error happened, WriteToCache would return error and we break.
      if (iWrite < 0)
      {
        CLog::Log(LOGERROR, "CFileCache::{} - <{}> error writing to cache", __FUNCTION__,
                  m_sourcePath);
        m_bReadError = true;
        m_bStop = true;
        break;
      }
      else if (iWrite == 0)
      {
        m_pCache->GetSpaceEvent().Wait(5ms);
      }

      iTotalWrite += iWrite;

      // check if seek was asked. otherwise if cache is full we'll freeze.
      if (m_seekEvent.Wait(0ms))
      {
        if (!m_bStop)
          m_seekEvent.Set(); // make sure we get the seek event later.
        break;
      }
    }

    m_writePos += iTotalWrite;

    // under estimate write rate by a second, to
    // avoid uncertainty at start of caching
    m_writeRateActual = average.Rate(m_writePos, 1000);

   /* NOTE: We can only reliably test for low speed condition, when the cache is *really*
    * filling. This is because as soon as it's full the average-
    * rate will become approximately the current-rate which can flag false
    * low read-rate conditions.
    */
    if (m_bFilling && m_forwardCacheSize != 0)
    {
      const int64_t forward = m_pCache->WaitForData(0, 0ms);
      if (forward + m_chunkSize >= m_forwardCacheSize)
      {
        if (m_writeRateActual < m_writeRate)
          m_writeRateLowSpeed = m_writeRateActual.load();

        m_bFilling = false;
      }
    }
  }
}

void CFileCache::OnExit()
{
  m_bStop = true;

  // make sure cache is set to mark end of file (read may be waiting).
  if (m_pCache)
    m_pCache->EndOfInput();

  // just in case someone's waiting...
  m_seekEnded.Set();
}

bool CFileCache::Exists(const CURL& url)
{
  return CFile::Exists(url.Get());
}

int CFileCache::Stat(const CURL& url, struct __stat64* buffer)
{
  return CFile::Stat(url.Get(), buffer);
}

ssize_t CFileCache::Read(void* lpBuf, size_t uiBufSize)
{
  std::unique_lock lock(m_sync);
  if (uiBufSize == 0)
    return 0;
  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy!", __FUNCTION__,
              m_sourcePath);
    return -1;
  }
  int64_t iRc;

  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

retry:
  // attempt to read
  iRc = m_pCache->ReadFromCache((char *)lpBuf, uiBufSize);
  if (iRc > 0)
  {
    m_readPos += iRc;
    return (int)iRc;
  }

  if (iRc == CACHE_RC_WOULD_BLOCK)
  {
    if (!m_sourcePositionValid)
    {
      SetLastError(m_seekError != 0 ? m_seekError : EIO);
      return -1;
    }

    // just wait for some data to show up
    iRc = m_pCache->WaitForData(1, 10s);
    if (iRc > 0)
      goto retry;
    if (!m_sourcePositionValid)
    {
      SetLastError(m_seekError != 0 ? m_seekError : EIO);
      return -1;
    }
  }

  if (iRc == CACHE_RC_TIMEOUT)
  {
    CLog::Log(LOGWARNING, "CFileCache::{} - <{}> timeout waiting for data", __FUNCTION__,
              m_sourcePath);
    return -1;
  }

  if (iRc == 0)
  {
    if (!m_sourcePositionValid)
    {
      SetLastError(m_seekError != 0 ? m_seekError : EIO);
      return -1;
    }
    // Some cache strategies (e.g. CCircularCache) return 0 both at end of input and
    // when WaitForData timed out with no data. Only a real end of input is EOF.
    if (!m_pCache->IsEndOfInput())
    {
      CLog::Log(LOGWARNING, "CFileCache::{} - <{}> timeout waiting for data", __FUNCTION__,
                m_sourcePath);
      return -1;
    }
    // The writer may have appended its final bytes and marked end of input after
    // WaitForData returned 0; drain them before reporting EOF.
    iRc = m_pCache->ReadFromCache((char*)lpBuf, uiBufSize);
    if (iRc > 0)
    {
      m_readPos += iRc;
      return (int)iRc;
    }
    if (iRc < 0)
      return -1;
    if (m_bReadError)
    {
      SetLastError(EIO);
      return -1;
    }
    return 0;
  }

  if (iRc == CACHE_RC_ERROR)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> cache strategy returned error", __FUNCTION__,
              m_sourcePath);
    SetLastError(EIO);
    return -1;
  }

  // unknown error code
  CLog::Log(LOGERROR, "CFileCache::{} - <{}> cache strategy returned unknown error code {}",
            __FUNCTION__, m_sourcePath, (int)iRc);
  return -1;
}

int64_t CFileCache::Seek(int64_t iFilePosition, int iWhence)
{
  std::unique_lock lock(m_sync);

  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy!", __FUNCTION__,
              m_sourcePath);
    return -1;
  }

  int64_t iCurPos = m_readPos;
  int64_t iTarget = iFilePosition;
  if (iWhence == SEEK_END)
    iTarget = m_fileSize + iTarget;
  else if (iWhence == SEEK_CUR)
    iTarget = iCurPos + iTarget;
  else if (iWhence != SEEK_SET)
    return -1;

  if (iTarget == m_readPos && m_sourcePositionValid && m_pCache->IsReadPositionValid())
    return m_readPos;

  const bool sourcePositionInvalid = !m_sourcePositionValid;
  const bool pastEOF = m_fileSize > 0 && iTarget > m_fileSize;
  m_nSeekResult = CACHE_RC_ERROR;
  if (!pastEOF || m_seekPossible == 0)
  {
    m_pCache->SetWriteRate(
        pastEOF || !m_scaleFillThrough
            ? 0
            : static_cast<uint32_t>(uint64_t{m_sourceRate.load()} * m_reseekMs.load() / 250));
    m_fillTarget = iTarget;
    m_fillThrough = !pastEOF && iTarget > m_pCache->CachedDataEndPos();
    m_nSeekResult = m_pCache->Seek(iTarget);
    m_fillThrough = false;
  }
  if (m_nSeekResult != iTarget || sourcePositionInvalid)
  {
    if (m_seekPossible == 0)
    {
      if (sourcePositionInvalid && m_nSeekResult == iTarget)
        m_pCache->Seek(m_readPos);
      if (sourcePositionInvalid)
      {
        SetLastError(m_seekError != 0 ? m_seekError : EIO);
        return -1;
      }
      return m_nSeekResult;
    }

    // Never request closer to end than one chunk. Speeds up tag reading
    m_seekPos = m_fileSize > 0 ? std::min(iTarget, std::max((int64_t)0, m_fileSize - m_chunkSize))
                               : iTarget;

    m_nSeekResult = -1;
    m_seekError = 0;
    m_seekEnded.Reset();
    m_seekEvent.Set();
    while (!m_seekEnded.Wait(100ms))
    {
      // SeekEnded will never be set if FileCache thread is not running
      if (!CThread::IsRunning())
        return -1;
    }

    if (m_nSeekResult != m_seekPos)
    {
      SetLastError(m_seekError);
      return -1;
    }

    /* wait for any remaining data */
    if(m_seekPos < iTarget)
    {
      CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> waiting for position {}", __FUNCTION__,
                m_sourcePath, iTarget);
      if (m_pCache->WaitForData(static_cast<uint32_t>(iTarget - m_seekPos), 10s) <
          iTarget - m_seekPos)
      {
        CLog::Log(LOGWARNING, "CFileCache::{} - <{}> failed to get remaining data", __FUNCTION__,
                  m_sourcePath);
        return -1;
      }
      m_pCache->Seek(iTarget);
    }
    m_readPos = iTarget;
  }
  else
    m_readPos = iTarget;

  return iTarget;
}

void CFileCache::Close()
{
  StopThread();

  std::unique_lock lock(m_sync);
  if (m_pCache)
    m_pCache->Close();

  m_source->Close();
}

int64_t CFileCache::GetPosition()
{
  return m_readPos;
}

int64_t CFileCache::GetLength()
{
  return m_fileSize;
}

void CFileCache::StopThread(bool bWait /*= true*/)
{
  m_bStop = true;
  //Process could be waiting for seekEvent
  m_seekEvent.Set();
  CThread::StopThread(bWait);
}

const std::string CFileCache::GetProperty(XFILE::FileProperty type, const std::string &name) const
{
  if (!m_source->GetImplementation())
    return IFile::GetProperty(type, name);

  return m_source->GetImplementation()->GetProperty(type, name);
}

int CFileCache::IoControl(IOControl request, void* param)
{
  if (request == IOControl::CACHE_STATUS)
  {
    SCacheStatus* status = (SCacheStatus*)param;
    status->maxforward = m_maxForward;
    status->forward = m_pCache->WaitForData(0, 0ms);
    status->maxrate = m_writeRate;
    status->currate = m_writeRateActual;
    status->lowrate = m_writeRateLowSpeed.exchange(0); // Reset low speed condition
    return 0;
  }

  if (request == IOControl::CACHE_SETRATE)
  {
    m_writeRate = *static_cast<uint32_t*>(param);

    const double mBits = m_writeRate / 1024.0 / 1024.0 * 8.0; // Mbit/s

    // calculates wait time inversely proportional to the bitrate
    // and limited between 30 - 100 ms
    const int wait = std::clamp(static_cast<int>(110.0 - mBits), 30, 100);

    m_processWait = std::chrono::milliseconds(wait);

    CLog::Log(LOGDEBUG,
              "CFileCache::IoControl - setting maxRate to {:.2f} Mbit/s with processWait of {} ms",
              mBits, wait);
    return 0;
  }

  if (request == IOControl::SEEK_POSSIBLE)
    return m_seekPossible;

  if (request == IOControl::CACHE_READ_ERROR)
    return (m_bReadError.load(std::memory_order_acquire) ||
            !m_sourcePositionValid.load(std::memory_order_acquire))
               ? 1
               : 0;

  return -1;
}
