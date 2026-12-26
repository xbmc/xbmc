/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/CacheStrategy.h"
#include "filesystem/CircularCache.h"
#include "filesystem/FileCache.h"
#include "filesystem/IFileTypes.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "threads/test/TestHelpers.h"

#if !defined(TARGET_WINDOWS)
#include "platform/posix/ConvUtils.h"
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <future>
#include <iterator>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
class CGatedFileCacheSource : public IFileCacheSource
{
public:
  enum class Operation
  {
    READ,
    SEEK,
  };

  struct SeekOutcome
  {
    int64_t result;
    int error;
  };

  bool Open(const CURL& url, unsigned int flags) override
  {
    m_firstRead = true;
    m_allowFirstRead.Reset();
    m_continuousGate.Reset();
    m_zeroReadEntered.Reset();
    return true;
  }

  void Close() override
  {
    m_allowFirstRead.Set();
    m_continuousGate.Set();
    m_zeroReadGate.Set();
  }

  ssize_t Read(void* buffer, size_t size) override
  {
    if (m_recordNextOperation.exchange(false))
    {
      m_nextOperation.set_value(Operation::READ);
      m_operationRecorded = true;
    }

    if (m_firstRead)
    {
      m_firstRead = false;
      m_firstReadEntered.Set();
      m_allowFirstRead.Wait();
      const size_t count = std::min(size, m_firstReadSize);
      for (size_t index = 0; index < count; ++index)
        static_cast<unsigned char*>(buffer)[index] = static_cast<unsigned char>(index);
      m_position += count;
      return static_cast<ssize_t>(count);
    }

    if (m_failReads != 0)
    {
      if (m_failReads > 0)
        --m_failReads;
      return -1;
    }

    if (m_positionUncertain)
    {
      static_cast<unsigned char*>(buffer)[0] = 0xa5;
      ++m_position;
      return 1;
    }

    if (m_continuousReadSize > 0)
    {
      m_continuousGate.Wait();
      const size_t count = std::min(size, m_continuousReadSize);
      for (size_t index = 0; index < count; ++index)
        static_cast<unsigned char*>(buffer)[index] = static_cast<unsigned char>(m_position + index);
      m_position += count;
      return static_cast<ssize_t>(count);
    }

    m_zeroReadEntered.Set();
    m_zeroReadGate.Wait();
    return 0;
  }

  int64_t Seek(int64_t position, int whence) override
  {
    if (m_recordNextOperation.exchange(false))
    {
      m_nextOperation.set_value(Operation::SEEK);
      m_operationRecorded = true;
    }

    m_seekEntered.Set();
    if (m_nextSeekOutcome < m_seekOutcomes.size())
    {
      const SeekOutcome outcome = m_seekOutcomes[m_nextSeekOutcome++];
      m_position = position;
      m_positionUncertain = outcome.result != position;
      if (m_positionUncertain && !m_operationRecorded)
        m_recordNextOperation = true;
      SetLastError(outcome.error);
      return outcome.result;
    }

    m_position = position;
    m_positionUncertain = false;
    SetLastError(0);
    return position;
  }

  int64_t GetLength() override { return m_length; }
  int GetChunkSize() override { return m_chunkSize; }
  int IoControl(IOControl request, void* param) override
  {
    if (request == IOControl::SEEK_POSSIBLE)
    {
      SetLastError(EACCES);
      return m_seekPossible;
    }
    return 0;
  }
  IFile* GetImplementation() override { return nullptr; }

  void AddSeekOutcome(int64_t result, int error)
  {
    m_seekOutcomes.emplace_back(SeekOutcome{result, error});
  }
  void SetLength(int64_t length) { m_length = length; }
  void SetChunkSize(int size) { m_chunkSize = size; }
  void SetFirstReadSize(size_t size) { m_firstReadSize = size; }
  void SetSeekPossible(int possible) { m_seekPossible = possible; }
  void SetContinuousReadSize(size_t size) { m_continuousReadSize = size; }
  void OpenContinuousGate() { m_continuousGate.Set(); }
  void SetFailReads(int count = -1) { m_failReads = count; }
  int64_t GetSourcePosition() const { return m_position; }
  std::future<Operation> GetNextOperation() { return m_nextOperation.get_future(); }
  bool WaitForFirstRead(std::chrono::milliseconds timeout)
  {
    return m_firstReadEntered.Wait(timeout);
  }
  bool WaitForSeek(std::chrono::milliseconds timeout) { return m_seekEntered.Wait(timeout); }
  bool WaitForZeroRead(std::chrono::milliseconds timeout)
  {
    return m_zeroReadEntered.Wait(timeout);
  }
  void AllowFirstRead() { m_allowFirstRead.Set(); }
  void HoldZeroReads() { m_zeroReadGate.Reset(); }
  void ReleaseZeroReads() { m_zeroReadGate.Set(); }

private:
  bool m_firstRead{true};
  int m_failReads{0};
  bool m_positionUncertain{false};
  bool m_operationRecorded{false};
  int64_t m_position{0};
  int64_t m_length{1024 * 1024};
  int m_chunkSize{64 * 1024};
  int m_seekPossible{1};
  size_t m_continuousReadSize{0};
  CEvent m_continuousGate{true};
  size_t m_firstReadSize{1};
  size_t m_nextSeekOutcome{0};
  std::vector<SeekOutcome> m_seekOutcomes;
  std::atomic<bool> m_recordNextOperation{false};
  std::promise<Operation> m_nextOperation;
  CEvent m_firstReadEntered{true};
  CEvent m_allowFirstRead{true};
  CEvent m_seekEntered{true};
  CEvent m_zeroReadEntered{true};
  CEvent m_zeroReadGate{true, true};
};

class CSeekWaitCircularCache : public CCircularCache
{
public:
  using CCircularCache::CCircularCache;

  int64_t WaitForData(uint32_t minimum, std::chrono::milliseconds timeout) override
  {
    if (minimum > 1)
      m_seekWaitEntered.Set();
    return CCircularCache::WaitForData(minimum, timeout);
  }

  bool WaitForSeekWait(std::chrono::milliseconds timeout)
  {
    return m_seekWaitEntered.Wait(timeout);
  }

private:
  CEvent m_seekWaitEntered{true};
};

// Opens the continuous gate on destruction. CFileCache::Close() joins the worker
// thread before closing the source, so a test aborting with the gate closed would
// hang the join instead of failing.
struct ContinuousGateOpener
{
  ~ContinuousGateOpener() { source->OpenContinuousGate(); }
  CGatedFileCacheSource* source;
};

// Opens the zero-read gate on destruction so an aborted test cannot leave the worker blocked.
struct ZeroReadGateOpener
{
  ~ZeroReadGateOpener() { source->ReleaseZeroReads(); }
  CGatedFileCacheSource* source;
};

} // namespace

class TestFileCache : public CFileCache
{
public:
  TestFileCache(unsigned int flags, std::unique_ptr<IFileCacheSource> source)
    : CFileCache(flags, std::move(source))
  {
  }

  bool WaitForSeekRequest(std::chrono::milliseconds timeout)
  {
    return waitForWaiters(m_seekEnded, 1, timeout);
  }

  // A CEventGroup waiter can be signalled by the delayed group phase of an
  // already consumed CEvent::Set(), replaying a completed seek.
  bool WaitForDirectSeekWait(std::chrono::milliseconds timeout)
  {
    return waitForWaiters(m_seekEvent, 1, timeout);
  }

  void SetCacheStrategy(std::unique_ptr<CCacheStrategy> strategy, size_t forwardSize)
  {
    m_pCache = std::move(strategy);
    m_forwardCacheSize = forwardSize;
    m_maxForward = forwardSize;
  }

  bool WaitForCachedBytes(int64_t minimum, std::chrono::milliseconds timeout)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (m_pCache->WaitForData(0, 0ms) < minimum)
    {
      if (std::chrono::steady_clock::now() >= deadline)
        return false;
      std::this_thread::sleep_for(5ms);
    }
    return true;
  }
};

namespace
{
struct SeekResult
{
  int64_t position;
  DWORD error;
};

SeekResult SeekWithError(CFileCache& cache, int64_t position)
{
  const int64_t result = cache.Seek(position, SEEK_SET);
  return {result, GetLastError()};
}
} // namespace

TEST(TestFileCache, NormalSourceSeekReturnsRequestedPosition)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  auto seekResult =
      std::async(std::launch::async, [&]() { return cache.Seek(256 * 1024, SEEK_SET); });
  sourcePtr->AllowFirstRead();

  const bool seekEntered = sourcePtr->WaitForSeek(5s);
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  cache.Close();

  ASSERT_TRUE(readEntered);
  ASSERT_TRUE(seekEntered);
  ASSERT_TRUE(seekReady);
  EXPECT_EQ(256 * 1024, seekResult.get());
}

TEST(TestFileCache, FailedSourceSeekPropagatesErrorAndQuarantinesReads)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->AddSeekOutcome(-1, ECONNRESET);
  auto nextOperation = sourcePtr->GetNextOperation();
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  auto firstSeek =
      std::async(std::launch::async, [&]() { return SeekWithError(cache, 256 * 1024); });
  sourcePtr->AllowFirstRead();

  const bool firstSeekEntered = sourcePtr->WaitForSeek(5s);
  const bool firstSeekReady = firstSeek.wait_for(5s) == std::future_status::ready;
  SeekResult firstResult{};
  if (firstSeekReady)
    firstResult = firstSeek.get();
  else
  {
    cache.Close();
    ASSERT_TRUE(firstSeekReady);
  }

  auto secondSeek = std::async(std::launch::async, [&]() { return cache.Seek(0, SEEK_SET); });
  const bool operationReady = nextOperation.wait_for(5s) == std::future_status::ready;
  CGatedFileCacheSource::Operation operation{CGatedFileCacheSource::Operation::READ};
  if (operationReady)
    operation = nextOperation.get();
  const bool secondSeekReady = secondSeek.wait_for(5s) == std::future_status::ready;
  cache.Close();

  ASSERT_TRUE(readEntered);
  ASSERT_TRUE(firstSeekEntered);
  ASSERT_TRUE(firstSeekReady);
  EXPECT_EQ(-1, firstResult.position);
  EXPECT_EQ(ECONNRESET, firstResult.error);
  ASSERT_TRUE(operationReady);
  EXPECT_EQ(CGatedFileCacheSource::Operation::SEEK, operation);
  ASSERT_TRUE(secondSeekReady);
  EXPECT_EQ(0, secondSeek.get());
}

TEST(TestFileCache, WrongPositiveSourceSeekResultIsFailure)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->AddSeekOutcome(256 * 1024 + 1, 0);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  auto seekResult =
      std::async(std::launch::async, [&]() { return SeekWithError(cache, 256 * 1024); });
  sourcePtr->AllowFirstRead();

  const bool seekEntered = sourcePtr->WaitForSeek(5s);
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  SeekResult result{};
  if (seekReady)
    result = seekResult.get();
  cache.Close();

  ASSERT_TRUE(readEntered);
  ASSERT_TRUE(seekEntered);
  ASSERT_TRUE(seekReady);
  EXPECT_EQ(-1, result.position);
  EXPECT_EQ(EIO, result.error);
}

TEST(TestFileCache, FailedSourceSeekLeavesCacheReadPositionUnchanged)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetFirstReadSize(64);
  sourcePtr->AddSeekOutcome(-1, ECONNRESET);
  sourcePtr->AddSeekOutcome(-1, ECONNRESET);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  auto firstSeek =
      std::async(std::launch::async, [&]() { return SeekWithError(cache, 256 * 1024); });
  sourcePtr->AllowFirstRead();
  const bool firstSeekReady = firstSeek.wait_for(5s) == std::future_status::ready;
  SeekResult firstResult{};
  if (firstSeekReady)
    firstResult = firstSeek.get();
  else
  {
    cache.Close();
    ASSERT_TRUE(firstSeekReady);
  }

  auto secondSeek = std::async(std::launch::async, [&]() { return SeekWithError(cache, 32); });
  const bool secondSeekReady = secondSeek.wait_for(5s) == std::future_status::ready;
  SeekResult secondResult{};
  if (secondSeekReady)
    secondResult = secondSeek.get();
  else
  {
    cache.Close();
    ASSERT_TRUE(secondSeekReady);
  }

  unsigned char value = 0xff;
  const ssize_t bytesRead = cache.Read(&value, 1);
  const int64_t position = cache.GetPosition();
  cache.Close();

  ASSERT_TRUE(readEntered);
  ASSERT_TRUE(firstSeekReady);
  ASSERT_TRUE(secondSeekReady);
  EXPECT_EQ(-1, firstResult.position);
  EXPECT_EQ(-1, secondResult.position);
  EXPECT_EQ(1, bytesRead);
  EXPECT_EQ(0, value);
  EXPECT_EQ(1, position);
}

TEST(TestFileCache, ReadFailsPromptlyAfterQuarantinedCacheDrains)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->AddSeekOutcome(-1, ECONNRESET);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  auto seekResult =
      std::async(std::launch::async, [&]() { return SeekWithError(cache, 256 * 1024); });
  sourcePtr->AllowFirstRead();
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }

  unsigned char value = 0xff;
  const ssize_t cachedRead = cache.Read(&value, 1);
  auto failedRead = std::async(std::launch::async,
                               [&]()
                               {
                                 unsigned char nextValue{};
                                 const ssize_t result = cache.Read(&nextValue, 1);
                                 return std::pair{result, GetLastError()};
                               });
  const bool readFailedPromptly = failedRead.wait_for(1s) == std::future_status::ready;
  cache.Close();
  const bool failedReadReady = failedRead.wait_for(5s) == std::future_status::ready;

  ASSERT_TRUE(readEntered);
  ASSERT_TRUE(seekReady);
  EXPECT_EQ(-1, seekResult.get().position);
  EXPECT_EQ(1, cachedRead);
  EXPECT_EQ(0, value);
  ASSERT_TRUE(readFailedPromptly);
  ASSERT_TRUE(failedReadReady);
  const auto [readResult, readError] = failedRead.get();
  EXPECT_EQ(-1, readResult);
  EXPECT_EQ(ECONNRESET, readError);
}

TEST(TestFileCache, EOFDoesNotReplayCompletedSeek)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(64);
  sourcePtr->SetFirstReadSize(64);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  // Seeking beyond the file completes a worker seek clamped to zero.
  auto seek = std::async(std::launch::async, [&]() { return cache.Seek(256 * 1024, SEEK_SET); });
  const bool seekRequested = cache.WaitForSeekRequest(5s);
  sourcePtr->AllowFirstRead();
  const bool seekReady = seek.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }
  ASSERT_TRUE(readEntered);
  ASSERT_TRUE(seekRequested);
  EXPECT_EQ(-1, seek.get());
  ASSERT_TRUE(cache.WaitForDirectSeekWait(5s));

  unsigned char value = 0xff;
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(0, value);
  EXPECT_EQ(1, cache.GetPosition());
  cache.Close();
}

TEST(TestFileCache, DiskCacheReadWithMoreThan4GiBAvailable)
{
  class LargeDiskCache : public CSimpleFileCache
  {
  public:
    void SetWritePosition(int64_t position)
    {
      m_nWritePosition.store(position, std::memory_order_release);
    }
  };

  constexpr int64_t fourGiB = int64_t{1} << 32;
  // Simulate the write position of a large cache without allocating 4 GiB.
  // The actual cached file contains all the bytes requested by these reads.
  for (const int64_t available : {fourGiB - 1, fourGiB, fourGiB + 1, 2 * fourGiB})
  {
    SCOPED_TRACE(available);
    LargeDiskCache cache;
    ASSERT_EQ(CACHE_RC_OK, cache.Open());

    const char expected[] = {'a', 'b', 'c', 'd'};
    ASSERT_EQ(sizeof(expected), cache.WriteToCache(expected, sizeof(expected)));
    cache.SetWritePosition(available);

    char actual[sizeof(expected)]{};
    EXPECT_EQ(sizeof(actual), cache.ReadFromCache(actual, sizeof(actual)));
    EXPECT_TRUE(std::equal(std::begin(expected), std::end(expected), std::begin(actual)));
    EXPECT_EQ(available - static_cast<int64_t>(sizeof(actual)), cache.GetAvailableRead());
  }
}

TEST(TestFileCache, UnknownSizeDiskCacheDoesNotStarve)
{
  using namespace std::chrono_literals;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_TRUE(settings);
  const int memorySize = settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE);
  settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, 0);

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(0); // unknown size, as with streams
  ssize_t result = -1;
  {
    TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
    if (cache.Open(CURL{"mock://server/stream"}))
    {
      sourcePtr->AllowFirstRead();
      unsigned char value = 0xff;
      result = cache.Read(&value, 1);
      cache.Close();
    }
  }
  settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, memorySize);

  EXPECT_EQ(1, result);
}

TEST(TestFileCache, NonSeekableSourceFailedSeekPreservesReadPosition)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(64);
  sourcePtr->SetFirstReadSize(64);
  sourcePtr->SetSeekPossible(0);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();

  // Consume half of the cached data so the cache read position is behind the end
  unsigned char buffer[32];
  ASSERT_EQ(32, cache.Read(buffer, sizeof(buffer)));
  for (size_t index = 0; index < sizeof(buffer); ++index)
    ASSERT_EQ(index, buffer[index]);

  // The source is at end of input, so the forward seek past the cached end
  // cannot be satisfied, and a source that cannot seek gives no recovery
  EXPECT_EQ(-1, cache.Seek(100, SEEK_SET));

  // The remaining cached data must still be served at the correct positions
  unsigned char value = 0xff;
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(32, value);
  EXPECT_EQ(33, cache.GetPosition());
  cache.Close();
}

TEST(TestFileCache, InWindowForwardSeekSucceedsWhenDataArrives)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetFirstReadSize(64);
  sourcePtr->SetContinuousReadSize(64);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};

  constexpr size_t frontSize = 3 * 64 * 1024;
  auto strategy = std::make_unique<CSeekWaitCircularCache>(frontSize, 64 * 1024);
  auto* strategyPtr = strategy.get();
  cache.SetCacheStrategy(std::move(strategy), frontSize);

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();

  // Consume half of the first cached chunk; the worker then blocks in the gated read
  unsigned char buffer[32];
  ASSERT_EQ(32, cache.Read(buffer, sizeof(buffer)));

  // Seek forward past the cached end but within the wait window. The cache waits
  // for the missing bytes instead of reseeking the source.
  auto seekResult = std::async(std::launch::async, [&]() { return cache.Seek(100, SEEK_SET); });
  const bool seekWaitEntered = strategyPtr->WaitForSeekWait(2s);
  sourcePtr->OpenContinuousGate();
  const bool seekReady = seekResult.wait_for(10s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }
  ASSERT_TRUE(seekWaitEntered);

  EXPECT_EQ(100, seekResult.get());
  EXPECT_EQ(100, cache.GetPosition());

  // The stream content is position-derived: the byte at position 100 has value 100
  unsigned char value = 0xff;
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(100, value);
  EXPECT_EQ(101, cache.GetPosition());
  cache.Close();
}

TEST(TestFileCache, SeekBeyondWaitWindowDoesNotMutateCache)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(64);
  sourcePtr->SetFirstReadSize(64);
  sourcePtr->SetSeekPossible(0);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();

  unsigned char buffer[32];
  ASSERT_EQ(32, cache.Read(buffer, sizeof(buffer)));

  // Position 100064 is the cached end plus the full wait window: no wait is
  // attempted, the failure is immediate, and the read position is untouched
  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(-1, cache.Seek(64 + 100000, SEEK_SET));
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_LT(elapsed, 1s);

  unsigned char value = 0xff;
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(32, value);
  EXPECT_EQ(33, cache.GetPosition());
  cache.Close();
}

TEST(TestFileCache, NonSeekableSourceFailedSeekFailsReadsWhenPositionOverwritten)
{
  using namespace std::chrono_literals;

  constexpr size_t chunkSize = 16 * 1024;
  constexpr size_t frontSize = 4 * chunkSize;
  constexpr size_t backSize = chunkSize;
  constexpr size_t cacheSize = frontSize + backSize;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(static_cast<int64_t>(cacheSize + chunkSize));
  sourcePtr->SetChunkSize(static_cast<int>(chunkSize));
  sourcePtr->SetFirstReadSize(chunkSize);
  sourcePtr->SetContinuousReadSize(chunkSize);
  sourcePtr->SetSeekPossible(0);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};
  cache.SetCacheStrategy(std::make_unique<CCircularCache>(frontSize, backSize), frontSize);

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();
  sourcePtr->OpenContinuousGate();

  // Let the worker fill the entire 80 KiB circular buffer before seeking
  ASSERT_TRUE(cache.WaitForCachedBytes(static_cast<int64_t>(cacheSize), 5s));

  unsigned char buffer[32];
  ASSERT_EQ(32, cache.Read(buffer, sizeof(buffer)));
  ASSERT_EQ(32, cache.GetPosition());
  EXPECT_EQ(32, cache.Seek(32, SEEK_SET));

  // Seek within the 100000-byte wait window past the end of the 96 KiB stream.
  // The worker writes the final 16 KiB chunk and hits EOF, wrapping the buffer
  // past offset 32 so the wait fails and the unread position is lost.
  EXPECT_EQ(-1, cache.Seek(static_cast<int64_t>(cacheSize) + 90000, SEEK_SET));
  EXPECT_EQ(32, cache.GetPosition());
  EXPECT_EQ(-1, cache.Seek(32, SEEK_SET));

  // Subsequent reads must fail instead of returning bytes from the wrapped start
  unsigned char value = 0xff;
  EXPECT_EQ(-1, cache.Read(&value, 1));
  EXPECT_EQ(EIO, GetLastError());
  EXPECT_EQ(32, cache.GetPosition());

  // Seeking to a position still inside the cache recovers reading
  const int64_t cachedPos = static_cast<int64_t>(cacheSize) + 5;
  EXPECT_EQ(cachedPos, cache.Seek(cachedPos, SEEK_SET));
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(5, value);
  EXPECT_EQ(cachedPos + 1, cache.GetPosition());
  cache.Close();
}

TEST(TestFileCache, StalledSourceReadReportsErrorNotEOF)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  // The first source read stays gated, so the cache never receives data
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  if (!readEntered)
    sourcePtr->AllowFirstRead();
  ASSERT_TRUE(readEntered);

  unsigned char value = 0xff;
  const auto start = std::chrono::steady_clock::now();
  const ssize_t result = cache.Read(&value, 1);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  // Release the gated worker so Close() can join it
  sourcePtr->AllowFirstRead();
  cache.Close();

  EXPECT_EQ(-1, result);
  EXPECT_GE(elapsed, 8s);
}

TEST(TestFileCache, SourceReadErrorIsReportedAfterCachedData)
{
  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetFailReads();
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();

  unsigned char value = 0xff;
  const ssize_t cachedRead = cache.Read(&value, 1);
  const ssize_t failedRead = cache.Read(&value, 1);
  const DWORD error = GetLastError();
  cache.Close();

  EXPECT_EQ(1, cachedRead);
  EXPECT_EQ(-1, failedRead);
  EXPECT_EQ(EIO, error);
}

// A source that fails once and then returns 0, as CCurlFile does after a hard
// error, truncates the file just the same: the end of input is the failure,
// not the end of the file, though the reads before it ended returned 0
TEST(TestFileCache, SourceReadErrorIsReportedWhenZeroReadsFollow)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetFirstReadSize(64);
  sourcePtr->SetFailReads(1);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ZeroReadGateOpener gateOpener{sourcePtr};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->HoldZeroReads();
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(sourcePtr->WaitForZeroRead(5s));

  unsigned char buffer[64];
  ASSERT_EQ(64, cache.Read(buffer, sizeof(buffer)));
  sourcePtr->ReleaseZeroReads();
  const ssize_t count = cache.Read(buffer, 1);
  const DWORD error = GetLastError();
  const int readErrorControl = cache.IoControl(IOControl::CACHE_READ_ERROR, nullptr);
  cache.Close();

  EXPECT_EQ(-1, count);
  EXPECT_EQ(EIO, error);
  EXPECT_EQ(1, readErrorControl);
}

TEST(TestFileCache, SourceReadZeroBeforeKnownSizeReportsErrorNotEOF)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(128);
  sourcePtr->SetFirstReadSize(64);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ZeroReadGateOpener gateOpener{sourcePtr};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->HoldZeroReads();
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(sourcePtr->WaitForZeroRead(5s));

  unsigned char buffer[64];
  ASSERT_EQ(64, cache.Read(buffer, sizeof(buffer)));
  sourcePtr->ReleaseZeroReads();
  const ssize_t count = cache.Read(buffer, 1);
  const DWORD error = GetLastError();
  cache.Close();

  EXPECT_EQ(-1, count);
  EXPECT_EQ(EIO, error);
}

TEST(TestFileCache, KnownSizeEndOfInputReportsEOF)
{
  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(64);
  sourcePtr->SetFirstReadSize(64);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();

  unsigned char buffer[64];
  ASSERT_EQ(64, cache.Read(buffer, sizeof(buffer)));
  const ssize_t count = cache.Read(buffer, 1);
  const int readErrorControl = cache.IoControl(IOControl::CACHE_READ_ERROR, nullptr);
  cache.Close();

  EXPECT_EQ(0, count);
  EXPECT_EQ(0, readErrorControl);
}

TEST(TestFileCache, UnknownSizeSeekSeeksSource)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(0);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  const bool readEntered = sourcePtr->WaitForFirstRead(5s);
  auto seekResult =
      std::async(std::launch::async, [&]() { return cache.Seek(256 * 1024, SEEK_SET); });
  sourcePtr->AllowFirstRead();
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }
  const int64_t forwardSeek = seekResult.get();
  // Position 0 is no longer cached after the full reset to 256 KiB
  const int64_t startSeek = cache.Seek(0, SEEK_SET);
  cache.Close();

  ASSERT_TRUE(readEntered);
  EXPECT_EQ(256 * 1024, forwardSeek);
  EXPECT_EQ(0, startSeek);
  EXPECT_EQ(0, sourcePtr->GetSourcePosition());
}

#ifdef _WIN64
TEST(TestFileCache, CircularCacheMapsMoreThan4GiB)
{
  constexpr size_t fourGiB = size_t{1} << 32;
  CCircularCache cache(fourGiB, 1024 * 1024);
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  // Position 4 GiB is stored in the last MiB of the buffer
  ASSERT_TRUE(cache.Reset(fourGiB));
  char value = 'a';
  ASSERT_EQ(1, cache.WriteToCache(&value, 1));
  value = 0;
  EXPECT_EQ(1, cache.ReadFromCache(&value, 1));
  EXPECT_EQ('a', value);
}
#endif

TEST(TestFileCache, NegativeMemorySizeUsesDiskCache)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_TRUE(settings);
  const int memorySize = settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE);
  settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, -1);

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  SCacheStatus status{};
  bool opened = false;
  {
    TestFileCache cache{0, std::move(source)};
    opened = cache.Open(CURL{"mock://server/file.bin"});
    if (opened)
    {
      cache.IoControl(IOControl::CACHE_STATUS, &status);
      sourcePtr->AllowFirstRead();
      cache.Close();
    }
  }
  settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, memorySize);

  ASSERT_TRUE(opened);
  EXPECT_EQ(1024u * 1024u, status.maxforward);
}

TEST(TestFileCache, DoubleCacheSpaceEventFollowsActiveCache)
{
  using namespace std::chrono_literals;

  CDoubleCache cache(new CCircularCache(1024, 1024));
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  char buffer[512] = {};
  ASSERT_EQ(512, cache.WriteToCache(buffer, sizeof(buffer)));
  ASSERT_EQ(512, cache.ReadFromCache(buffer, sizeof(buffer)));
  EXPECT_TRUE(cache.GetSpaceEvent().Wait(0ms));

  // An uncached position swaps in the other inner cache
  ASSERT_TRUE(cache.Reset(1024 * 1024));
  ASSERT_EQ(512, cache.WriteToCache(buffer, sizeof(buffer)));
  ASSERT_EQ(512, cache.ReadFromCache(buffer, sizeof(buffer)));
  EXPECT_TRUE(cache.GetSpaceEvent().Wait(0ms));
}
