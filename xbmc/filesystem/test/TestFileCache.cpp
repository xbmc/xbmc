/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/CircularCache.h"
#include "filesystem/FileCache.h"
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
      if (m_position >= m_gateAfterBytes)
        m_continuousGate.Wait();
      if (m_readDelay.count() > 0)
        std::this_thread::sleep_for(m_readDelay);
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
  void SetGateAfterBytes(int64_t bytes) { m_gateAfterBytes = bytes; }
  void SetReadDelay(std::chrono::milliseconds delay) { m_readDelay = delay; }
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
  int64_t m_gateAfterBytes{0};
  std::chrono::milliseconds m_readDelay{0};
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

  void SetReseekMs(uint32_t ms) { m_reseekMs = ms; }

  void SetCacheStrategy(std::unique_ptr<CCacheStrategy> strategy, size_t forwardSize)
  {
    m_pCache = std::move(strategy);
    m_forwardCacheSize = forwardSize;
    m_maxForward = forwardSize;
  }

  uint32_t GetSourceRate() const { return m_sourceRate.load(); }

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
  EXPECT_TRUE(sourcePtr->WaitForSeek(5s));
  EXPECT_LT(cache.GetSourceRate(), 1024u);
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

TEST(TestFileCache, ForwardSeekBeyondFloorFillsThroughAtScaledRate)
{
  using namespace std::chrono_literals;

  // At 1 MiB/s with a 250 ms budget, the scaled fill-through window is 256 KiB:
  // a 200 KiB gap is waited through even though it exceeds the 100000-byte floor.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  constexpr int64_t initialBytes = 256 * 1024;
  std::vector<char> chunk(32 * 1024);
  int64_t written = 0;
  while (written < initialBytes)
  {
    for (size_t i = 0; i < chunk.size(); ++i)
      chunk[i] = static_cast<char>(written + i);
    written += cache.WriteToCache(chunk.data(), chunk.size());
  }

  cache.SetWriteRate(1024 * 1024);

  constexpr int64_t target = initialBytes + 200 * 1024;
  std::thread writer(
      [&]()
      {
        if (!cache.WaitForSeekWait(5s))
          return;
        while (cache.CachedDataEndPos() < target + static_cast<int64_t>(chunk.size()))
        {
          const int64_t end = cache.CachedDataEndPos();
          for (size_t i = 0; i < chunk.size(); ++i)
            chunk[i] = static_cast<char>(end + i);
          if (cache.WriteToCache(chunk.data(), chunk.size()) == 0)
            std::this_thread::sleep_for(1ms);
        }
      });

  const int64_t result = cache.Seek(target);
  writer.join();

  EXPECT_EQ(target, result);
  EXPECT_TRUE(cache.IsReadPositionValid());
  char byte = 0;
  EXPECT_EQ(1, cache.ReadFromCache(&byte, 1));
  EXPECT_EQ(static_cast<char>(target), byte);
  cache.Close();
}

TEST(TestFileCache, ForwardSeekScaledFillStallingFailsAfterBudget)
{
  using namespace std::chrono_literals;

  // A 200 KiB gap is inside the scaled window (1 MiB/s * 250 ms = 256 KiB),
  // but nothing ever fills it. The seek must give up after the first budget
  // instead of waiting out the full 1 s scaled timeout.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(32 * 1024, 0x5a);
  int64_t written = 0;
  while (written < 256 * 1024)
    written += cache.WriteToCache(chunk.data(), chunk.size());

  cache.SetWriteRate(1024 * 1024);

  const int64_t target = cache.CachedDataEndPos() + 200 * 1024;
  const auto start = std::chrono::steady_clock::now();
  const int64_t result = cache.Seek(target);
  const auto elapsed = std::chrono::steady_clock::now() - start;

  EXPECT_EQ(CACHE_RC_ERROR, result);
  EXPECT_GE(elapsed, 200ms);
  EXPECT_LT(elapsed, 600ms);
  cache.Close();
}

TEST(TestFileCache, ForwardSeekScaledFillOnPaceSucceeds)
{
  using namespace std::chrono_literals;

  // The writer fills the 200 KiB gap at ~400 KiB/s: not done within the first
  // 250 ms step, but on pace at every check and complete well inside the 1 s
  // scaled timeout, so the seek waits for the fill and succeeds. The writer
  // paces itself against the elapsed clock so a late wakeup is caught up on
  // the next loop instead of shifting the whole schedule.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(4 * 1024);
  int64_t written = 0;
  while (written < 256 * 1024)
  {
    for (size_t i = 0; i < chunk.size(); ++i)
      chunk[i] = static_cast<char>(written + i);
    written += cache.WriteToCache(chunk.data(), chunk.size());
  }

  cache.SetWriteRate(1024 * 1024);

  const int64_t startEnd = cache.CachedDataEndPos();
  const int64_t target = startEnd + 200 * 1024;
  std::thread writer(
      [&]()
      {
        if (!cache.WaitForSeekWait(5s))
          return;
        const auto start = std::chrono::steady_clock::now();
        while (cache.CachedDataEndPos() < target + static_cast<int64_t>(chunk.size()))
        {
          const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - start);
          const int64_t due = startEnd + elapsed.count() * 400 * 1024 / 1000; // 400 KiB/s
          const int64_t end = cache.CachedDataEndPos();
          if (end >= due)
          {
            std::this_thread::sleep_for(5ms);
            continue;
          }
          for (size_t i = 0; i < chunk.size(); ++i)
            chunk[i] = static_cast<char>(end + i);
          if (cache.WriteToCache(chunk.data(), chunk.size()) == 0)
            std::this_thread::sleep_for(1ms);
        }
      });

  const int64_t result = cache.Seek(target);
  writer.join();

  EXPECT_EQ(target, result);
  EXPECT_TRUE(cache.IsReadPositionValid());
  char byte = 0;
  EXPECT_EQ(1, cache.ReadFromCache(&byte, 1));
  EXPECT_EQ(static_cast<char>(target), byte);
  cache.Close();
}

TEST(TestFileCache, ForwardSeekScaledFillBurstThenStallFails)
{
  using namespace std::chrono_literals;

  // A 150 KiB burst inside the first step passes the first pace check for the
  // 200 KiB gap, but the fill then stalls completely. The rolling pace check
  // must give up once the second step delivers nothing, costing about two
  // steps instead of the full 1 s scaled timeout.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(32 * 1024);
  int64_t written = 0;
  while (written < 256 * 1024)
    written += cache.WriteToCache(chunk.data(), chunk.size());

  cache.SetWriteRate(1024 * 1024);

  const int64_t target = cache.CachedDataEndPos() + 200 * 1024;
  std::thread writer(
      [&]()
      {
        if (!cache.WaitForSeekWait(5s))
          return;
        int64_t burst = 150 * 1024;
        while (burst > 0)
        {
          const auto part = static_cast<size_t>(std::min<int64_t>(chunk.size(), burst));
          const int wrote = cache.WriteToCache(chunk.data(), part);
          if (wrote == 0)
            std::this_thread::sleep_for(1ms);
          else
            burst -= wrote;
        }
      });

  const auto start = std::chrono::steady_clock::now();
  const int64_t result = cache.Seek(target);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  writer.join();

  EXPECT_EQ(CACHE_RC_ERROR, result);
  EXPECT_GE(elapsed, 400ms);
  EXPECT_LT(elapsed, 800ms);
  cache.Close();
}

TEST(TestFileCache, ForwardSeekBeyondRateWindowFailsFast)
{
  using namespace std::chrono_literals;

  // Writable space (1 MiB) is larger than the gap (300 KiB), so only the
  // rate-scaled cap (1 MiB/s * 250 ms = 256 KiB) rejects this seek.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 1024 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(32 * 1024, 0x5a);
  int64_t written = 0;
  while (written < 256 * 1024)
    written += cache.WriteToCache(chunk.data(), chunk.size());

  cache.SetWriteRate(1024 * 1024);

  const int64_t target = cache.CachedDataEndPos() + 300 * 1024;
  const int64_t result = cache.Seek(target);

  EXPECT_EQ(CACHE_RC_ERROR, result);
  EXPECT_FALSE(cache.WaitForSeekWait(0ms));
  cache.Close();
}

TEST(TestFileCache, ForwardSeekBeyondWritableSpaceFailsFast)
{
  using namespace std::chrono_literals;

  // The rate-scaled window (10 MiB/s * 250 ms = 2.5 MiB) is larger than the
  // gap (600 KiB), so only the writable-space cap (512 KiB) rejects this seek.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(32 * 1024, 0x5a);
  int64_t written = 0;
  while (written < 256 * 1024)
    written += cache.WriteToCache(chunk.data(), chunk.size());

  cache.SetWriteRate(10 * 1024 * 1024);

  const int64_t target = cache.CachedDataEndPos() + 600 * 1024;
  const int64_t result = cache.Seek(target);

  EXPECT_EQ(CACHE_RC_ERROR, result);
  EXPECT_FALSE(cache.WaitForSeekWait(0ms));
  cache.Close();
}

TEST(TestFileCache, ForwardSeekFloorAppliesWhenWriteRateZeroOrLow)
{
  using namespace std::chrono_literals;

  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(32 * 1024, 0x5a);
  int64_t written = 0;
  while (written < 128 * 1024)
    written += cache.WriteToCache(chunk.data(), chunk.size());

  const int64_t initialEnd = cache.CachedDataEndPos();

  // Unknown rate uses the 100000-byte floor
  cache.SetWriteRate(0);
  EXPECT_EQ(CACHE_RC_ERROR, cache.Seek(initialEnd + 100000));
  EXPECT_FALSE(cache.WaitForSeekWait(0ms));

  // Low rate (10 KB/s * 250 ms = 2500 B) also clamps to the 100000-byte floor
  cache.SetWriteRate(10000);
  EXPECT_EQ(CACHE_RC_ERROR, cache.Seek(initialEnd + 100000));
  EXPECT_FALSE(cache.WaitForSeekWait(0ms));

  const int64_t target = initialEnd + 90000;
  std::thread writer(
      [&]()
      {
        if (!cache.WaitForSeekWait(5s))
          return;
        while (cache.CachedDataEndPos() < target + static_cast<int64_t>(chunk.size()))
        {
          if (cache.WriteToCache(chunk.data(), chunk.size()) == 0)
            std::this_thread::sleep_for(1ms);
        }
      });

  EXPECT_EQ(target, cache.Seek(target));
  writer.join();
  cache.Close();
}

TEST(TestFileCache, ForwardFillThroughPreservesUnreadCursorWhenSpaceAvailable)
{
  using namespace std::chrono_literals;

  // With 512 KiB writable space and 256 KiB written starting at cursor 0,
  // seeking to 456 KiB fits without moving m_cur, so unread data stays visible
  // to WaitForData(0, 0ms) during the wait.
  constexpr size_t backSize = 128 * 1024;
  constexpr size_t frontSize = 512 * 1024;
  CSeekWaitCircularCache cache{frontSize, backSize};
  ASSERT_EQ(CACHE_RC_OK, cache.Open());

  std::vector<char> chunk(32 * 1024, 0x33);
  int64_t written = 0;
  while (written < 256 * 1024)
    written += cache.WriteToCache(chunk.data(), chunk.size());

  cache.SetWriteRate(1024 * 1024);

  constexpr int64_t target = 256 * 1024 + 200 * 1024;
  auto seekResult = std::async(std::launch::async, [&]() { return cache.Seek(target); });
  ASSERT_TRUE(cache.WaitForSeekWait(2s));
  EXPECT_EQ(256 * 1024, cache.WaitForData(0, 0ms));
  cache.EndOfInput();
  EXPECT_EQ(CACHE_RC_ERROR, seekResult.get());
  EXPECT_TRUE(cache.IsReadPositionValid());
  char byte = 0;
  EXPECT_EQ(1, cache.ReadFromCache(&byte, 1));
  EXPECT_EQ(0x33, byte);
  cache.Close();
}

TEST(TestFileCache, ForwardFillThroughDoesNotReseekSourceAndPreservesWindow)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(768 * 1024);
  sourcePtr->SetChunkSize(64 * 1024);
  sourcePtr->SetFirstReadSize(64 * 1024);
  sourcePtr->SetContinuousReadSize(64 * 1024);
  // Gate only after several unblocked reads have measured source throughput
  sourcePtr->SetGateAfterBytes(512 * 1024);
  sourcePtr->SetReadDelay(1ms);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};

  constexpr size_t backSize = 256 * 1024;
  constexpr size_t frontSize = 768 * 1024;
  // Wrap in a double cache like multi-stream video playback does, so the
  // rate hint has to be forwarded to the active cache to take effect
  auto circular = std::make_unique<CSeekWaitCircularCache>(frontSize, backSize);
  auto* strategyPtr = circular.get();
  cache.SetCacheStrategy(std::make_unique<CDoubleCache>(circular.release()), frontSize);

  constexpr int64_t initialBytes = 512 * 1024;
  ASSERT_TRUE(cache.Open(CURL{"http://server/movie.mkv"}));
  cache.SetReseekMs(250);
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(cache.WaitForCachedBytes(initialBytes, 5s));
  ASSERT_GT(cache.GetSourceRate(), 1024u * 1024u);

  // Enable rate throttling (32 KB/s) that would stall a 200 KiB fill past the
  // 1s scaled timeout if fill-through did not bypass the limiter
  uint32_t throttleRate = 32 * 1024;
  ASSERT_EQ(0, cache.IoControl(IOControl::CACHE_SETRATE, &throttleRate));

  std::vector<unsigned char> buffer(128 * 1024);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), cache.Read(buffer.data(), buffer.size()));
  const int64_t readPos = cache.GetPosition();
  ASSERT_EQ(static_cast<int64_t>(buffer.size()), readPos);

  constexpr int64_t target = initialBytes + 200 * 1024;
  auto seekResult = std::async(std::launch::async, [&]() { return cache.Seek(target, SEEK_SET); });
  const bool seekWaitEntered = strategyPtr->WaitForSeekWait(2s);
  sourcePtr->OpenContinuousGate();
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }
  ASSERT_TRUE(seekWaitEntered);

  EXPECT_EQ(target, seekResult.get());
  EXPECT_EQ(target, cache.GetPosition());
  EXPECT_FALSE(sourcePtr->WaitForSeek(0ms));

  unsigned char value = 0xff;
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(static_cast<unsigned char>(target), value);

  // Backward coverage survived the fill-through without reseeking the source
  EXPECT_EQ(readPos, cache.Seek(readPos, SEEK_SET));
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(static_cast<unsigned char>(readPos), value);
  EXPECT_FALSE(sourcePtr->WaitForSeek(0ms));

  cache.Close();
}

// Until a reseek of 1 ms or more has been measured the scaled window is zero:
// a skip past the 100000-byte floor reseeks the source at once instead of
// filling through, whatever the measured rate.
TEST(TestFileCache, ForwardSeekBeyondFloorReseeksBeforeAnyMeasuredReseek)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(768 * 1024);
  sourcePtr->SetChunkSize(64 * 1024);
  sourcePtr->SetFirstReadSize(64 * 1024);
  sourcePtr->SetContinuousReadSize(64 * 1024);
  sourcePtr->SetGateAfterBytes(512 * 1024);
  sourcePtr->SetReadDelay(1ms);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};

  constexpr size_t backSize = 256 * 1024;
  constexpr size_t frontSize = 768 * 1024;
  auto circular = std::make_unique<CSeekWaitCircularCache>(frontSize, backSize);
  auto* strategyPtr = circular.get();
  cache.SetCacheStrategy(std::make_unique<CDoubleCache>(circular.release()), frontSize);

  constexpr int64_t initialBytes = 512 * 1024;
  ASSERT_TRUE(cache.Open(CURL{"http://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(cache.WaitForCachedBytes(initialBytes, 5s));
  ASSERT_GT(cache.GetSourceRate(), 1024u * 1024u);

  std::vector<unsigned char> buffer(128 * 1024);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), cache.Read(buffer.data(), buffer.size()));

  // 200 KiB past the cached end: inside the scaled window had a 250 ms reseek
  // been measured, past the floor while none has
  constexpr int64_t target = initialBytes + 200 * 1024;
  auto seekResult = std::async(std::launch::async, [&]() { return cache.Seek(target, SEEK_SET); });
  sourcePtr->OpenContinuousGate();
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }

  EXPECT_EQ(target, seekResult.get());
  EXPECT_TRUE(sourcePtr->WaitForSeek(2s));
  EXPECT_FALSE(strategyPtr->WaitForSeekWait(0ms));
  cache.Close();
}

TEST(TestFileCache, ForwardFillThroughNonDivisibleChunkSizeReachesTarget)
{
  using namespace std::chrono_literals;

  // Writable space (448 KiB) is not divisible by chunkSize (128 KiB), leaving
  // a tail smaller than one chunk. Without partial reads during fill-through,
  // a seek gap of 420 KiB stalls at 384 KiB and reseeks the source.
  constexpr size_t chunkSize = 128 * 1024;
  constexpr size_t frontSize = 3 * chunkSize + 64 * 1024;
  constexpr size_t backSize = 1024 * 1024;
  constexpr int64_t initialBytes = 1280 * 1024;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(2 * 1024 * 1024);
  sourcePtr->SetChunkSize(static_cast<int>(chunkSize));
  sourcePtr->SetFirstReadSize(chunkSize);
  sourcePtr->SetContinuousReadSize(chunkSize);
  sourcePtr->SetGateAfterBytes(initialBytes);
  sourcePtr->SetReadDelay(1ms);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};

  auto circular = std::make_unique<CSeekWaitCircularCache>(frontSize, backSize);
  auto* strategyPtr = circular.get();
  cache.SetCacheStrategy(std::move(circular), frontSize);

  ASSERT_TRUE(cache.Open(CURL{"http://server/movie.mkv"}));
  cache.SetReseekMs(250);
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(cache.WaitForCachedBytes(initialBytes, 5s));
  ASSERT_GT(cache.GetSourceRate(), 1700u * 1024u);

  constexpr int64_t target = initialBytes + 420 * 1024;
  auto seekResult = std::async(std::launch::async, [&]() { return cache.Seek(target, SEEK_SET); });
  const bool seekWaitEntered = strategyPtr->WaitForSeekWait(2s);
  sourcePtr->OpenContinuousGate();
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }
  ASSERT_TRUE(seekWaitEntered);

  EXPECT_EQ(target, seekResult.get());
  EXPECT_FALSE(sourcePtr->WaitForSeek(0ms));
  unsigned char value = 0xff;
  EXPECT_EQ(1, cache.Read(&value, 1));
  EXPECT_EQ(static_cast<unsigned char>(target), value);
  cache.Close();
}

TEST(TestFileCache, SeekPastEOFOnSeekableSourceSkipsFillThrough)
{
  using namespace std::chrono_literals;

  // Target (600 KiB) is past EOF (576 KiB) while within the 100000-byte floor
  // past cached end (512 KiB). Seek must skip fill-through immediately rather
  // than waiting on the gated source.
  constexpr size_t chunkSize = 64 * 1024;
  constexpr size_t frontSize = 768 * 1024;
  constexpr size_t backSize = 256 * 1024;
  constexpr int64_t initialBytes = 512 * 1024;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetLength(576 * 1024);
  sourcePtr->SetChunkSize(static_cast<int>(chunkSize));
  sourcePtr->SetFirstReadSize(chunkSize);
  sourcePtr->SetContinuousReadSize(chunkSize);
  sourcePtr->SetGateAfterBytes(initialBytes);
  sourcePtr->SetReadDelay(1ms);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};

  auto circular = std::make_unique<CSeekWaitCircularCache>(frontSize, backSize);
  auto* strategyPtr = circular.get();
  cache.SetCacheStrategy(std::move(circular), frontSize);

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(cache.WaitForCachedBytes(initialBytes, 5s));
  ASSERT_GT(cache.GetSourceRate(), 1024u * 1024u);

  auto seekResult =
      std::async(std::launch::async, [&]() { return cache.Seek(600 * 1024, SEEK_SET); });
  const bool seekRequested = cache.WaitForSeekRequest(500ms);
  const bool seekWaitEntered = strategyPtr->WaitForSeekWait(0ms);
  sourcePtr->OpenContinuousGate();
  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  if (!seekReady)
  {
    cache.Close();
    ASSERT_TRUE(seekReady);
  }

  ASSERT_TRUE(seekRequested);
  EXPECT_FALSE(seekWaitEntered);
  cache.Close();
}

TEST(TestFileCache, ForwardSeekBeyondFloorOnShareReseeksSource)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetFirstReadSize(64 * 1024);
  sourcePtr->SetContinuousReadSize(64 * 1024);
  sourcePtr->SetGateAfterBytes(512 * 1024);
  sourcePtr->SetReadDelay(1ms);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};
  auto circular = std::make_unique<CSeekWaitCircularCache>(768 * 1024, 256 * 1024);
  auto* strategyPtr = circular.get();
  cache.SetCacheStrategy(std::move(circular), 768 * 1024);

  ASSERT_TRUE(cache.Open(CURL{"nfs://server/movie.mkv"}));
  cache.SetReseekMs(250);
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(cache.WaitForCachedBytes(512 * 1024, 5s));

  auto seekResult =
      std::async(std::launch::async, [&]() { return cache.Seek(712 * 1024, SEEK_SET); });
  EXPECT_TRUE(cache.WaitForSeekRequest(5s));
  EXPECT_FALSE(strategyPtr->WaitForSeekWait(0ms));
  sourcePtr->OpenContinuousGate();
  EXPECT_EQ(712 * 1024, seekResult.get());
  cache.Close();
}

TEST(TestFileCache, SeekPastEOFOnNonSeekableSourceKeepsFloor)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetSeekPossible(0);
  sourcePtr->SetLength(640 * 1024);
  sourcePtr->SetFirstReadSize(64 * 1024);
  sourcePtr->SetContinuousReadSize(64 * 1024);
  sourcePtr->SetGateAfterBytes(512 * 1024);
  sourcePtr->SetReadDelay(1ms);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};
  auto circular = std::make_unique<CSeekWaitCircularCache>(768 * 1024, 256 * 1024);
  auto* strategyPtr = circular.get();
  cache.SetCacheStrategy(std::move(circular), 768 * 1024);

  ASSERT_TRUE(cache.Open(CURL{"http://server/movie.mkv"}));
  cache.SetReseekMs(250);
  sourcePtr->AllowFirstRead();
  ASSERT_TRUE(cache.WaitForCachedBytes(512 * 1024, 5s));

  // 188 KiB past the cached end: inside the scaled window, beyond the floor
  EXPECT_EQ(-1, cache.Seek(700 * 1024, SEEK_SET));
  EXPECT_FALSE(strategyPtr->WaitForSeekWait(0ms));
  sourcePtr->OpenContinuousGate();
  cache.Close();
}

TEST(TestFileCache, FailedReadDuringFillThroughIsRetriedPromptly)
{
  using namespace std::chrono_literals;

  auto source = std::make_unique<CGatedFileCacheSource>();
  auto* sourcePtr = source.get();
  sourcePtr->SetFirstReadSize(64 * 1024);
  sourcePtr->SetContinuousReadSize(64 * 1024);
  TestFileCache cache{READ_AUDIO_VIDEO, std::move(source)};
  ContinuousGateOpener gateOpener{sourcePtr};
  cache.SetCacheStrategy(std::make_unique<CCircularCache>(192 * 1024, 64 * 1024), 192 * 1024);

  ASSERT_TRUE(cache.Open(CURL{"mock://server/movie.mkv"}));
  sourcePtr->OpenContinuousGate();
  sourcePtr->AllowFirstRead();
  // The full cache keeps the worker from reading until the seek makes room
  ASSERT_TRUE(cache.WaitForCachedBytes(256 * 1024, 5s));
  sourcePtr->SetFailReads(1);

  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(306 * 1024, cache.Seek(306 * 1024, SEEK_SET));
  EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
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

  // Seek within the wait window past the end of the 96 KiB stream.
  // The worker writes the final 16 KiB chunk and hits EOF, wrapping the buffer
  // past offset 32 so the wait fails and the unread position is lost.
  EXPECT_EQ(-1, cache.Seek(static_cast<int64_t>(cacheSize) + 32768, SEEK_SET));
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
