/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PasswordManager.h"
#include "ServiceBroker.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include "platform/posix/filesystem/SMBFile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <libsmbclient.h>

using namespace XFILE;

namespace
{
class CFakeSMBFileOperations : public SMBFileRecovery::ISMBFileOperations
{
public:
  void PauseNextResolve()
  {
    m_pauseNextResolve = true;
    m_resolveEntered.Reset();
    m_allowResolve.Reset();
  }
  bool WaitForResolveEntry(std::chrono::milliseconds timeout)
  {
    return m_resolveEntered.Wait(timeout);
  }
  void ResumeResolve() { m_allowResolve.Set(); }
  void FailNextOpen(int error) { m_nextOpenError = error; }
  void FailNextOpens(int error, int count)
  {
    m_opensError = error;
    m_opensToFail = count;
  }
  void SetAnswerWait(std::chrono::milliseconds wait) { m_answerWait = wait; }
  void FailNextRead(int error) { m_nextReadError = error; }
  void FailAllReads(int error) { m_readError = error; }
  void ReturnUnexpectedEofOnNextRead() { m_unexpectedEofOnNextRead = true; }
  void FailNextSeek(int error) { m_nextSeekError = error; }
  void FailNextAbsoluteSeek(int error) { m_nextAbsoluteSeekError = error; }
  void ReturnNextSeekPosition(int64_t position) { m_nextSeekPosition = position; }
  void SetFileSize(int64_t size) { m_fileSize = size; }
  void SetCurrentHandlePosition(int64_t position)
  {
    ASSERT_EQ(1u, m_handles.size());
    m_handles.begin()->second.position = position;
  }
  int OpenCount() const { return m_openCount; }
  const std::vector<std::string>& OpenPaths() const { return m_openPaths; }
  //! The contexts the opens were made on, in turn
  const std::vector<const CSmbContext*>& OpenContexts() const { return m_openContexts; }
  int ContextsMade() const { return m_contextsMade; }
  std::weak_ptr<CSmbContext> LastContextMade() const { return m_lastContextMade; }
  //! The calls made with a handle on another context than the one it was opened on
  int WrongContextCalls() const { return m_wrongContextCalls; }
  //! The files closed, and those left to their contexts to close (Abandon())
  int Closes() const { return m_closes; }
  int Abandoned() const { return m_abandoned; }
  //! The contexts a file left so handed back with their last use, to close
  int ContextsHandedBack() const { return m_handedBack; }
  //! Stops handing out the contexts made so far, as CSMB::Deinit() does
  void RetireContexts() { m_pool.RetireAll(); }

  CSmbContextLease GetContext(const CURL& url) override
  {
    return m_pool.Checkout(url.GetHostName(), 1,
                           [this, &url]
                           {
                             ++m_contextsMade;
                             auto context =
                                 std::make_shared<CSmbContext>(url.GetHostName(), nullptr);
                             m_lastContextMade = context;
                             return context;
                           });
  }
  CURL Resolve(const CURL& url) override
  {
    if (m_pauseNextResolve.exchange(false))
    {
      m_resolveEntered.Set();
      m_allowResolve.Wait();
    }
    return url;
  }
  std::string URLEncode(const CURL& url) override { return url.Get(); }

  SMBCFILE* Open(CSmbContext& context, const std::string& path, int flags) override
  {
    ++m_openCount;
    m_openPaths.emplace_back(path);
    m_openContexts.emplace_back(&context);
    if (m_nextOpenError != 0)
    {
      errno = m_nextOpenError;
      m_nextOpenError = 0;
      return nullptr;
    }
    if (m_opensToFail > 0)
    {
      --m_opensToFail;
      errno = m_opensError;
      return nullptr;
    }

    // a handle is never dereferenced, only told apart
    SMBCFILE* const file = reinterpret_cast<SMBCFILE*>(m_nextHandle++);
    m_handles.emplace(file, Handle{.context = &context});
    return file;
  }

  SMBCFILE* Create(CSmbContext& context, const std::string& path) override
  {
    return Open(context, path, 0);
  }

  int Stat(CSmbContext& context, const std::string& path, struct stat* buffer) override
  {
    buffer->st_size = m_fileSize;
    return 0;
  }

  int FStat(CSmbContext& context, SMBCFILE* file, struct stat* buffer) override
  {
    if (!OnItsContext(context, file))
    {
      errno = EBADF;
      return -1;
    }

    buffer->st_size = m_fileSize;
    return 0;
  }

  ssize_t Read(CSmbContext& context, SMBCFILE* file, void* buffer, size_t size) override
  {
    auto it = m_handles.find(file);
    if (!OnItsContext(context, file))
    {
      errno = EBADF;
      return -1;
    }

    if (m_nextReadError != 0)
    {
      errno = m_nextReadError;
      m_nextReadError = 0;
      return -1;
    }

    if (m_readError != 0)
    {
      errno = m_readError;
      return -1;
    }

    if (m_unexpectedEofOnNextRead)
    {
      m_unexpectedEofOnNextRead = false;
      it->second.unexpectedEof = true;
    }

    if (it->second.unexpectedEof)
      return 0;

    const size_t count = static_cast<size_t>(
        std::min<int64_t>(size, std::max<int64_t>(0, m_fileSize - it->second.position)));
    std::memset(buffer, 0x5a, count);
    it->second.position += count;
    return static_cast<ssize_t>(count);
  }

  int64_t Seek(CSmbContext& context, SMBCFILE* file, int64_t offset, int whence) override
  {
    auto it = m_handles.find(file);
    if (!OnItsContext(context, file))
    {
      errno = EBADF;
      return -1;
    }

    if (m_nextSeekError != 0)
    {
      errno = m_nextSeekError;
      m_nextSeekError = 0;
      return -1;
    }

    if (whence == SEEK_SET && m_nextAbsoluteSeekError != 0)
    {
      errno = m_nextAbsoluteSeekError;
      m_nextAbsoluteSeekError = 0;
      return -1;
    }

    if (m_nextSeekPosition >= 0)
    {
      const int64_t result = m_nextSeekPosition;
      m_nextSeekPosition = -1;
      it->second.position = result;
      return result;
    }

    int64_t target = offset;
    if (whence == SEEK_CUR)
      target += it->second.position;
    else if (whence == SEEK_END)
      target += m_fileSize;
    else if (whence != SEEK_SET)
    {
      errno = EINVAL;
      return -1;
    }

    if (target < 0)
    {
      errno = EINVAL;
      return -1;
    }

    it->second.position = target;
    return target;
  }

  int Close(CSmbContext& context, SMBCFILE* file) override
  {
    ++m_closes;
    if (!OnItsContext(context, file))
      return -1;
    m_handles.erase(file);
    return 0;
  }

  ssize_t Write(CSmbContext& context, SMBCFILE* file, const void* buffer, size_t size) override
  {
    auto it = m_handles.find(file);
    if (!OnItsContext(context, file))
    {
      errno = EBADF;
      return -1;
    }

    it->second.position += size;
    m_fileSize = std::max<int64_t>(m_fileSize, it->second.position);
    return static_cast<ssize_t>(size);
  }

  int Unlink(CSmbContext& context, const std::string& path) override { return 0; }
  int Rename(CSmbContext& context, const std::string& from, const std::string& to) override
  {
    return 0;
  }

  void Abandon(CSmbContextLease context, SMBCFILE* file) override
  {
    ++m_abandoned;
    // closed with its context, at once here, as CSMB::Abandon() closes it on a job
    m_handles.erase(file);
    const std::string key = context->GetKey();
    if (m_pool.RetireAndRelease(std::move(context)))
    {
      ++m_handedBack;
      m_pool.Closed(key);
    }
  }
  std::chrono::milliseconds AnswerWait() override { return m_answerWait; }

private:
  struct Handle
  {
    const CSmbContext* context{nullptr};
    int64_t position{0};
    bool unexpectedEof{false};
  };

  //! Whether file is open, on context
  bool OnItsContext(const CSmbContext& context, SMBCFILE* file)
  {
    const auto it = m_handles.find(file);
    if (it != m_handles.end() && it->second.context == &context)
      return true;
    if (it != m_handles.end())
      ++m_wrongContextCalls;
    errno = EBADF;
    return false;
  }

  uintptr_t m_nextHandle{100};
  int m_openCount{0};
  int m_nextOpenError{0};
  int m_opensError{0};
  int m_opensToFail{0};
  std::chrono::milliseconds m_answerWait{10000};
  int m_closes{0};
  int m_abandoned{0};
  int m_handedBack{0};
  int m_nextReadError{0};
  int m_readError{0};
  int m_nextSeekError{0};
  int m_nextAbsoluteSeekError{0};
  int64_t m_nextSeekPosition{-1};
  int64_t m_fileSize{4096};
  bool m_unexpectedEofOnNextRead{false};
  std::atomic<bool> m_pauseNextResolve{false};
  CEvent m_resolveEntered{true};
  CEvent m_allowResolve{true};
  std::unordered_map<SMBCFILE*, Handle> m_handles;
  std::vector<std::string> m_openPaths;
  std::vector<const CSmbContext*> m_openContexts;
  int m_contextsMade{0};
  std::weak_ptr<CSmbContext> m_lastContextMade;
  int m_wrongContextCalls{0};
  // destroyed before the members above, with the contexts it holds
  CSmbContextPool m_pool;
};

class TestSMBFile : public CSMBFile
{
public:
  explicit TestSMBFile(SMBFileRecovery::ISMBFileOperations& operations) : CSMBFile(operations) {}
};

class TestSMBFileRecovery : public testing::Test
{
protected:
  void SetUp() override { CPasswordManager::GetInstance().Clear(); }
  void TearDown() override { CPasswordManager::GetInstance().Clear(); }
};
} // namespace

TEST_F(TestSMBFileRecovery, NormalSeekReturnsExactLowLevelPosition)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  EXPECT_EQ(2048, file.Seek(2048, SEEK_SET));
  EXPECT_EQ(2048, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, SeekEndUsesCurrentFileSize)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};

  operations.SetFileSize(4096);
  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.SetFileSize(8192);

  EXPECT_EQ(8192, file.Seek(0, SEEK_END));
  EXPECT_EQ(8192, file.GetPosition());
  EXPECT_EQ(8192, file.GetLength());
}

TEST_F(TestSMBFileRecovery, RecoveredSeekEndUsesCurrentFileSize)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  operations.SetFileSize(4096);
  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.SetFileSize(2048);

  EXPECT_EQ(2048, file.Seek(0, SEEK_END));
  EXPECT_EQ(2048, file.GetPosition());
  EXPECT_EQ(2048, file.GetLength());
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, RecoveredSeekEndAppliesNegativeOffsetToCurrentFileSize)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  operations.SetFileSize(4096);
  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.SetFileSize(8192);

  EXPECT_EQ(8092, file.Seek(-100, SEEK_END));
  EXPECT_EQ(8092, file.GetPosition());
  EXPECT_EQ(8192, file.GetLength());
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, FailedSeekEndValidationInvalidatesDescriptor)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.SetFileSize(8192);
  operations.FailNextAbsoluteSeek(EACCES);

  EXPECT_EQ(-1, file.Seek(0, SEEK_END));
  EXPECT_EQ(EACCES, errno);
  EXPECT_EQ(-1, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, WritableRelativeSeekKeepsPhysicalCursorSemantics)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 100> buffer{};

  ASSERT_TRUE(file.OpenForWrite(CURL{"smb://127.0.0.1/share/output.mkv"}));
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Write(buffer.data(), buffer.size()));

  EXPECT_EQ(50, file.Seek(-50, SEEK_CUR));
  EXPECT_EQ(50, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, ResetBeforeSeekReopensAtRequestedPosition)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));

  EXPECT_EQ(3072, file.Seek(3072, SEEK_SET));
  EXPECT_EQ(3072, file.GetPosition());
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, InterruptedSequentialReadRecoversAtLogicalPosition)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ECONNRESET);

  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(static_cast<int64_t>(buffer.size()), file.GetPosition());
  EXPECT_EQ(2, operations.OpenCount());
  EXPECT_EQ(0, errno);
}

TEST_F(TestSMBFileRecovery, ResetDuringSeekReopensAtRequestedPosition)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextSeek(ECONNRESET);

  EXPECT_EQ(3072, file.Seek(3072, SEEK_SET));
  EXPECT_EQ(3072, file.GetPosition());
  EXPECT_EQ(2, operations.OpenCount());
  EXPECT_EQ(0, errno);
}

TEST_F(TestSMBFileRecovery, RelativeSeekUsesAuthoritativeLogicalPosition)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  operations.SetCurrentHandlePosition(1000);

  EXPECT_EQ(20, file.Seek(4, SEEK_CUR));
  EXPECT_EQ(20, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, WrongPositiveSeekResultIsFailure)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.ReturnNextSeekPosition(1024);

  EXPECT_EQ(-1, file.Seek(2048, SEEK_SET));
  EXPECT_EQ(EIO, errno);
  EXPECT_EQ(-1, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, SeekRetriesReconnectableReopenFailure)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextSeek(ECONNRESET);
  operations.FailNextOpen(ECONNRESET);

  EXPECT_EQ(3072, file.Seek(3072, SEEK_SET));
  EXPECT_EQ(3072, file.GetPosition());
  EXPECT_EQ(3, operations.OpenCount());
  EXPECT_EQ(0, errno);
}

TEST_F(TestSMBFileRecovery, NewerSeekSupersedesOverlappingReadRecovery)
{
  using namespace std::chrono_literals;

  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> recoveryBuffer{};
  std::array<std::byte, 8> postSeekBuffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.PauseNextResolve();
  operations.FailNextRead(ECONNRESET);
  auto readResult = std::async(std::launch::async,
                               [&]()
                               {
                                 const ssize_t result =
                                     file.Read(recoveryBuffer.data(), recoveryBuffer.size());
                                 return std::pair{result, errno};
                               });

  const bool resolveEntered = operations.WaitForResolveEntry(5s);
  auto seekResult = std::async(std::launch::async, [&]() { return file.Seek(3072, SEEK_SET); });
  const bool seekCompletedBeforeRelease = seekResult.wait_for(5s) == std::future_status::ready;
  operations.ResumeResolve();

  const bool seekReady = seekResult.wait_for(5s) == std::future_status::ready;
  ASSERT_EQ(std::future_status::ready, readResult.wait_for(5s));
  ASSERT_TRUE(resolveEntered);
  ASSERT_TRUE(seekCompletedBeforeRelease);
  ASSERT_TRUE(seekReady);
  EXPECT_EQ(3072, seekResult.get());
  const auto [bytesRead, readError] = readResult.get();
  EXPECT_EQ(-1, bytesRead);
  EXPECT_EQ(ECANCELED, readError);
  EXPECT_EQ(3072, file.GetPosition());
  EXPECT_EQ(static_cast<ssize_t>(postSeekBuffer.size()),
            file.Read(postSeekBuffer.data(), postSeekBuffer.size()));
  EXPECT_EQ(3080, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, SupersededSeeksDoNotConsumeReconnectAttempts)
{
  using namespace std::chrono_literals;

  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 8> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));

  auto seekWithError = [&](int64_t target)
  {
    const int64_t result = file.Seek(target, SEEK_SET);
    return std::pair{result, errno};
  };

  operations.PauseNextResolve();
  auto firstSeek = std::async(std::launch::async, seekWithError, 1024);
  const bool firstEntered = operations.WaitForResolveEntry(5s);
  operations.PauseNextResolve();
  auto secondSeek = std::async(std::launch::async, seekWithError, 1536);
  const bool secondEntered = operations.WaitForResolveEntry(5s);
  operations.PauseNextResolve();
  auto thirdSeek = std::async(std::launch::async, seekWithError, 2048);
  const bool thirdEntered = operations.WaitForResolveEntry(5s);

  auto finalSeek = std::async(std::launch::async, seekWithError, 3072);
  const bool finalReady = finalSeek.wait_for(5s) == std::future_status::ready;
  operations.ResumeResolve();

  const bool firstReady = firstSeek.wait_for(5s) == std::future_status::ready;
  const bool secondReady = secondSeek.wait_for(5s) == std::future_status::ready;
  const bool thirdReady = thirdSeek.wait_for(5s) == std::future_status::ready;

  ASSERT_TRUE(firstEntered);
  ASSERT_TRUE(secondEntered);
  ASSERT_TRUE(thirdEntered);
  ASSERT_TRUE(finalReady);
  ASSERT_TRUE(firstReady);
  ASSERT_TRUE(secondReady);
  ASSERT_TRUE(thirdReady);
  const auto firstResult = firstSeek.get();
  const auto secondResult = secondSeek.get();
  const auto thirdResult = thirdSeek.get();
  const auto finalResult = finalSeek.get();
  EXPECT_EQ(-1, firstResult.first);
  EXPECT_EQ(ECANCELED, firstResult.second);
  EXPECT_EQ(-1, secondResult.first);
  EXPECT_EQ(ECANCELED, secondResult.second);
  EXPECT_EQ(-1, thirdResult.first);
  EXPECT_EQ(ECANCELED, thirdResult.second);
  EXPECT_EQ(3072, finalResult.first);
  EXPECT_EQ(0, finalResult.second);
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, ReadCannotOvertakePendingSeekReopen)
{
  using namespace std::chrono_literals;

  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 8> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));

  operations.PauseNextResolve();
  auto seekResult = std::async(std::launch::async, [&]() { return file.Seek(3072, SEEK_SET); });
  EXPECT_TRUE(operations.WaitForResolveEntry(5s));
  auto readResult =
      std::async(std::launch::async, [&]() { return file.Read(buffer.data(), buffer.size()); });

  const auto readStatus = readResult.wait_for(5s);
  operations.ResumeResolve();
  ASSERT_EQ(std::future_status::ready, readStatus);
  EXPECT_EQ(-1, readResult.get());
  ASSERT_EQ(std::future_status::ready, seekResult.wait_for(5s));
  EXPECT_EQ(3072, seekResult.get());
  EXPECT_EQ(3072, file.GetPosition());
}

TEST_F(TestSMBFileRecovery, ReopenClearsDeadHandleUnexpectedEof)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.ReturnUnexpectedEofOnNextRead();

  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(static_cast<int64_t>(buffer.size()), file.GetPosition());
  EXPECT_EQ(2, operations.OpenCount());
  EXPECT_EQ(0, errno);
}

TEST_F(TestSMBFileRecovery, FailedRecoveredSeekReturnsFailure)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.FailNextSeek(EACCES);

  EXPECT_EQ(-1, file.Seek(2048, SEEK_SET));
  EXPECT_EQ(-1, file.GetPosition());
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, FailedReconnectReturnsPromptly)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.FailNextOpen(EACCES);

  EXPECT_EQ(-1, file.Seek(2048, SEEK_SET));
  EXPECT_EQ(EACCES, errno);
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, PendingDelegatedRecoveryKeepsCachedLength)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));

  EXPECT_EQ(4096, file.GetLength());
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, DelegatedRecoveryStopsAfterNonReconnectableReopenFailure)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.FailNextOpen(EACCES);

  EXPECT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(EACCES, errno);
  EXPECT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(2, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, DelegatedReadRecoveryIsBoundedWithoutProgress)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailAllReads(ECONNRESET);

  for (unsigned int attempt = 0; attempt < 10; ++attempt)
    EXPECT_EQ(-1, file.Read(buffer.data(), buffer.size()));

  EXPECT_EQ(4, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, RecoveredSeeksDoNotRefreshRetryBudgetWithoutReadProgress)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));

  for (int64_t target : {1024, 2048, 3072})
  {
    operations.FailNextRead(ECONNRESET);
    ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
    EXPECT_EQ(target, file.Seek(target, SEEK_SET));
  }

  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(-1, file.Seek(0, SEEK_SET));
  EXPECT_EQ(4, operations.OpenCount());
}

TEST_F(TestSMBFileRecovery, ReconnectUsesRememberedCredentials)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};
  CURL url{"smb://127.0.0.1/share/movie.mkv"};
  url.SetUserName("kodi");
  url.SetPassword("secret");

  ASSERT_TRUE(file.Open(url));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));

  ASSERT_EQ(2u, operations.OpenPaths().size());
  for (const std::string& path : operations.OpenPaths())
    EXPECT_EQ("smb://kodi:secret@127.0.0.1/share/movie.mkv", path);
}

TEST_F(TestSMBFileRecovery, ReconnectableReadErrors)
{
#ifdef ENETRESET
  EXPECT_TRUE(SMBFileRecovery::IsReconnectableReadError(ENETRESET));
#endif
  EXPECT_TRUE(SMBFileRecovery::IsReconnectableReadError(ECONNRESET));
  EXPECT_TRUE(SMBFileRecovery::IsReconnectableReadError(ECONNABORTED));
  EXPECT_TRUE(SMBFileRecovery::IsReconnectableReadError(ENOTCONN));
  EXPECT_TRUE(SMBFileRecovery::IsReconnectableReadError(EPIPE));
  EXPECT_TRUE(SMBFileRecovery::IsReconnectableReadError(ETIMEDOUT));

  EXPECT_FALSE(SMBFileRecovery::IsReconnectableReadError(0));
  EXPECT_FALSE(SMBFileRecovery::IsReconnectableReadError(EACCES));
  EXPECT_FALSE(SMBFileRecovery::IsReconnectableReadError(ENOENT));
  EXPECT_FALSE(SMBFileRecovery::IsReconnectableReadError(EINVAL));
  EXPECT_FALSE(SMBFileRecovery::IsReconnectableReadError(EIO));
}

TEST_F(TestSMBFileRecovery, ZeroBytesBeforeKnownFileEndIsInvalidEof)
{
  EXPECT_FALSE(SMBFileRecovery::IsValidEof(4095, 4096));
}

TEST_F(TestSMBFileRecovery, ZeroBytesAtOrBeyondKnownFileEndIsValidEof)
{
  EXPECT_TRUE(SMBFileRecovery::IsValidEof(4096, 4096));
  EXPECT_TRUE(SMBFileRecovery::IsValidEof(8192, 4096));
}

TEST_F(TestSMBFileRecovery, AFileStaysOnTheContextItWasOpenedOn)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(2048, file.Seek(2048, SEEK_SET));
  EXPECT_EQ(2048, file.GetPosition());
  struct __stat64 info = {};
  EXPECT_EQ(0, file.Stat(&info));
  file.Close();

  EXPECT_EQ(1, operations.ContextsMade());
  EXPECT_EQ(0, operations.WrongContextCalls());
}

TEST_F(TestSMBFileRecovery, AReopenAfterAReconnectableErrorStaysOnItsContext)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));

  ASSERT_EQ(2u, operations.OpenContexts().size());
  EXPECT_EQ(operations.OpenContexts()[0], operations.OpenContexts()[1]);
  EXPECT_EQ(1, operations.ContextsMade());
  EXPECT_EQ(0, operations.WrongContextCalls());
}

// As after CSMB::Deinit(), which closes the contexts once their files let them go
TEST_F(TestSMBFileRecovery, AReopenOnARetiredContextTakesAnotherOfTheServers)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.RetireContexts();
  // the file goes on reading on its context until it fails
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(32, file.GetPosition());

  ASSERT_EQ(2u, operations.OpenContexts().size());
  EXPECT_NE(operations.OpenContexts()[0], operations.OpenContexts()[1]);
  EXPECT_EQ(2, operations.ContextsMade());
  EXPECT_EQ(0, operations.WrongContextCalls());
}

TEST_F(TestSMBFileRecovery, ASeekAfterTheContextsAreRetiredReopensOnANewOne)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.RetireContexts();

  EXPECT_EQ(1024, file.Seek(1024, SEEK_SET));
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));

  ASSERT_EQ(2u, operations.OpenContexts().size());
  EXPECT_NE(operations.OpenContexts()[0], operations.OpenContexts()[1]);
  EXPECT_EQ(0, operations.WrongContextCalls());
}

TEST_F(TestSMBFileRecovery, AFileThatCantBeReadAnyMoreLetsGoOfItsContext)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  operations.FailNextOpen(EACCES);
  // the reopen fails for good
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));

  // a context without users is closed as it is retired
  const std::weak_ptr<CSmbContext> context = operations.LastContextMade();
  operations.RetireContexts();
  EXPECT_TRUE(context.expired());
}

TEST_F(TestSMBFileRecovery, AClosedFileLeavesItsContextToTheNext)
{
  CFakeSMBFileOperations operations;
  {
    TestSMBFile file{operations};
    ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/one.mkv"}));
  }
  TestSMBFile file{operations};
  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/two.mkv"}));

  EXPECT_EQ(1, operations.ContextsMade());
}

TEST_F(TestSMBFileRecovery, FilesOfOtherServersAreOnOtherContexts)
{
  CFakeSMBFileOperations operations;
  TestSMBFile first{operations};
  TestSMBFile second{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(first.Open(CURL{"smb://one/share/movie.mkv"}));
  ASSERT_TRUE(second.Open(CURL{"smb://two/share/movie.mkv"}));
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), first.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), second.Read(buffer.data(), buffer.size()));

  ASSERT_EQ(2u, operations.OpenContexts().size());
  EXPECT_NE(operations.OpenContexts()[0], operations.OpenContexts()[1]);
  EXPECT_EQ(0, operations.WrongContextCalls());
}

// A read without an answer, as on a connection that died across a device's sleep: closing the file
// would wait for libsmbclient's timeout twice, so the file is left to its context to close, and
// reopened on another
TEST_F(TestSMBFileRecovery, AFileWhoseReadGetsNoAnswerIsLeftToItsContextAndReopenedOnAnother)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ETIMEDOUT);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(16, file.GetPosition());

  EXPECT_EQ(0, operations.Closes());
  EXPECT_EQ(1, operations.Abandoned());
  EXPECT_EQ(1, operations.ContextsHandedBack());
  EXPECT_EQ(2, operations.ContextsMade());
  EXPECT_EQ(0, operations.WrongContextCalls());
}

TEST_F(TestSMBFileRecovery, AFileWhoseReadTheServerAnswersIsClosedThere)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ECONNRESET);
  ASSERT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));

  EXPECT_EQ(1, operations.Closes());
  EXPECT_EQ(0, operations.Abandoned());
  EXPECT_EQ(1, operations.ContextsMade());
}

TEST_F(TestSMBFileRecovery, AFileWhoseSeekGetsNoAnswerIsLeftToItsContextAndReopenedOnAnother)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextSeek(ETIMEDOUT);
  EXPECT_EQ(1024, file.Seek(1024, SEEK_SET));
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(1040, file.GetPosition());

  EXPECT_EQ(0, operations.Closes());
  EXPECT_EQ(1, operations.Abandoned());
  EXPECT_EQ(2, operations.ContextsMade());
}

// As the device woke before its network was back: once a read got no answer, a reopen that gets
// none is tried again past the attempts a recovery has, until the server answers
TEST_F(TestSMBFileRecovery, AReopenWithoutAnAnswerIsTriedAgainUntilTheServerAnswers)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ETIMEDOUT);
  operations.FailNextOpens(ENETUNREACH, 4);
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  // the first open, the four without an answer, and the one answered
  EXPECT_EQ(6, operations.OpenCount());
}

// as one through a tunnel or forward that drops the connection while the server can't be reached
TEST_F(TestSMBFileRecovery, AReopenThatIsResetAfterAReadWithoutAnAnswerIsTriedAgainToo)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ETIMEDOUT);
  operations.FailNextOpens(ECONNRESET, 4);
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(6, operations.OpenCount());
}

// a recovery the server answered keeps to its attempts
TEST_F(TestSMBFileRecovery, AReopenThatIsResetAfterAReadTheServerAnsweredIsTriedOnlyItsAttempts)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ECONNRESET);
  operations.FailNextOpens(ECONNRESET, 4);
  EXPECT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(ECONNRESET, errno);
  // the first open, and the recovery's three attempts
  EXPECT_EQ(4, operations.OpenCount());
}

// for no longer than closing the file would have waited
TEST_F(TestSMBFileRecovery, AReopenWithoutAnAnswerIsTriedAgainOnlyAWhile)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  std::array<std::byte, 16> buffer{};
  operations.SetAnswerWait(std::chrono::milliseconds{300});

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  operations.FailNextRead(ETIMEDOUT);
  operations.FailNextOpens(ENETUNREACH, 1000);
  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(ENETUNREACH, errno);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds{2});
  EXPECT_LE(operations.OpenCount(), 4);
}

TEST_F(TestSMBFileRecovery, AReadWithoutAnAnswerLeftToItsCallerToRetryReopensOnceTheServerAnswers)
{
  CFakeSMBFileOperations operations;
  TestSMBFile file{operations};
  bool retry = false;
  std::array<std::byte, 16> buffer{};

  ASSERT_TRUE(file.Open(CURL{"smb://127.0.0.1/share/movie.mkv"}));
  ASSERT_EQ(0, file.IoControl(IOControl::SET_RETRY, &retry));
  operations.FailNextRead(ETIMEDOUT);
  ASSERT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(0, operations.Closes());
  EXPECT_EQ(1, operations.Abandoned());

  operations.FailNextOpen(ENETUNREACH);
  EXPECT_EQ(-1, file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(ENETUNREACH, errno);
  EXPECT_EQ(static_cast<ssize_t>(buffer.size()), file.Read(buffer.data(), buffer.size()));
  EXPECT_EQ(2, operations.ContextsMade());
}

TEST(TestSMBServerKey, AServerIsKnownByItsHostInLowerCaseAndItsPort)
{
  EXPECT_EQ("mediabox", CSMB::GetServerKey(CURL{"smb://MediaBox/share/film.mkv"}));
  EXPECT_EQ("mediabox:4450", CSMB::GetServerKey(CURL{"smb://MediaBox:4450/share/"}));
}

// 445 is the port libsmbclient connects to where a URL gives none, so a server's URLs with it and
// without it share its contexts and its budget
TEST(TestSMBServerKey, AServerIsKnownWithoutSmbsOwnPort)
{
  EXPECT_EQ("mediabox", CSMB::GetServerKey(CURL{"smb://MediaBox:445/share/"}));
  EXPECT_EQ("[2001:db8::1]", CSMB::GetServerKey(CURL{"smb://[2001:0db8::0001]:445/share/"}));
}

TEST(TestSMBServerKey, AnIPv6AddressIsKnownInOneSpelling)
{
  EXPECT_EQ(CSMB::GetServerKey(CURL{"smb://[2001:db8::1]/share/"}),
            CSMB::GetServerKey(CURL{"smb://[2001:0DB8:0:0:0:0:0:1]/share/"}));
  EXPECT_EQ("[2001:db8::1]:4450", CSMB::GetServerKey(CURL{"smb://[2001:0db8::0001]:4450/share/"}));
}

TEST(TestSMBServerKey, AnIPv6AddressKeepsItsScopeAsGiven)
{
  CURL upper{"smb://server/share/"};
  upper.SetHostName("FE80:0::1%ETH0");
  CURL lower{"smb://server/share/"};
  lower.SetHostName("fe80::1%eth0");
  EXPECT_EQ("[fe80::1%ETH0]", CSMB::GetServerKey(upper));
  EXPECT_EQ("[fe80::1%eth0]", CSMB::GetServerKey(lower));
}

// As a share check that times out on a device waking from sleep: that isn't the share refusing a
// session
TEST(TestSMBConnectionError, ACheckWithoutAnAnswerIsntTheServersAnswer)
{
  for (const int error : {ETIMEDOUT, ENETDOWN, ENETUNREACH, EHOSTDOWN, EHOSTUNREACH})
    EXPECT_TRUE(CSMB::IsConnectionError(error)) << error;
  for (const int error : {0, EACCES, EPERM, ENOENT, EINVAL, EIO, ENODEV})
    EXPECT_FALSE(CSMB::IsConnectionError(error)) << error;
}

// A server at its limit of sessions refuses another as an error of the share check (EINVAL, from
// Samba's 'max connections' or Windows' STATUS_REQUEST_NOT_ACCEPTED), or turns the connection away:
// Samba's 'max smbd processes' closes it, which libsmbclient gives as ECONNABORTED, and a reset
// comes back as ENETRESET
TEST(TestSMBConnectionError, AConnectionTheServerRefusesOrClosesIsItsAnswer)
{
  for (const int error : {ECONNREFUSED, ECONNABORTED, ENETRESET, ECONNRESET, EPIPE, ENOTCONN})
    EXPECT_FALSE(CSMB::IsConnectionError(error)) << error;
}

// Deinit() and Reset() close the contexts without users, a checkout for their server waiting for
// those closes: no longer than they take
TEST(TestSMBContexts, ThoseClosedAsAllAreRetiredHoldUpACheckoutOnlyUntilClosed)
{
  smb.Deinit();
  for (const bool reset : {false, true})
  {
    ASSERT_TRUE(smb.GetContext(CURL{"smb://retiredone/share/"})) << reset;
    const auto start = std::chrono::steady_clock::now();
    if (reset)
      smb.Reset();
    else
      smb.Deinit();
    EXPECT_TRUE(smb.GetContext(CURL{"smb://retiredone/share/"})) << reset;
    EXPECT_LT(std::chrono::steady_clock::now() - start, CSmbContextPool::CLOSE_WAIT) << reset;
  }
  smb.Deinit();
}

TEST(TestSMBServerKey, AnIPv6AddressIsntTakenWithItsPortForAnother)
{
  EXPECT_EQ("[2001:db8::1]:4450", CSMB::GetServerKey(CURL{"smb://[2001:db8::1]:4450/share/"}));
  EXPECT_NE(CSMB::GetServerKey(CURL{"smb://[2001:db8::1]:4450/share/"}),
            CSMB::GetServerKey(CURL{"smb://[2001:db8::1:4450]/share/"}));
}

// Each context keeps the servers it connected to: libsmbclient looks for a server's open files only
// among those of the context it is asked about, so one context's server is no other's
TEST(TestSMBServerCache, AServerCachedOnOneContextIsNotFoundOnAnother)
{
  {
    const CSmbContextLease first = smb.GetContext(CURL{"smb://servera/share/"});
    const CSmbContextLease second = smb.GetContext(CURL{"smb://serverb/share/"});
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    SMBCCTX* const a = first->Get();
    SMBCCTX* const b = second->Get();
    ASSERT_NE(a, b);

    // never dereferenced, and gone again before the contexts are freed
    SMBCSRV* const server = reinterpret_cast<SMBCSRV*>(uintptr_t{0x2000});
    ASSERT_EQ(
        0, smbc_getFunctionAddCachedServer(a)(a, server, "servera", "share", "WORKGROUP", "guest"));
    EXPECT_EQ(server,
              smbc_getFunctionGetCachedServer(a)(a, "servera", "share", "WORKGROUP", "guest"));
    EXPECT_EQ(nullptr,
              smbc_getFunctionGetCachedServer(b)(b, "servera", "share", "WORKGROUP", "guest"));
    EXPECT_EQ(1, smbc_getFunctionPurgeCachedServers(a)(a));
    EXPECT_EQ(0, smbc_getFunctionPurgeCachedServers(b)(b));

    EXPECT_EQ(0, smbc_getFunctionRemoveCachedServer(a)(a, server));
    EXPECT_EQ(nullptr,
              smbc_getFunctionGetCachedServer(a)(a, "servera", "share", "WORKGROUP", "guest"));
  }
  smb.Deinit();
}

namespace
{
//! Kodi's SMB component logging, on or off, for as long as it lives
class CSambaLogging
{
public:
  explicit CSambaLogging(bool on)
    : m_settings(CServiceBroker::GetSettingsComponent()->GetSettings()),
      m_extraLogging(m_settings->GetBool(CSettings::SETTING_DEBUG_EXTRALOGGING)),
      m_components(m_settings->GetList(CSettings::SETTING_DEBUG_SETEXTRALOGLEVEL))
  {
    m_settings->SetBool(CSettings::SETTING_DEBUG_EXTRALOGGING, on);
    m_settings->SetList(CSettings::SETTING_DEBUG_SETEXTRALOGLEVEL, {CVariant{LOGSAMBA}});
    CServiceBroker::GetLogging().OnSettingsLoaded();
  }
  ~CSambaLogging()
  {
    m_settings->SetBool(CSettings::SETTING_DEBUG_EXTRALOGGING, m_extraLogging);
    m_settings->SetList(CSettings::SETTING_DEBUG_SETEXTRALOGLEVEL, m_components);
    CServiceBroker::GetLogging().OnSettingsLoaded();
  }
  CSambaLogging(const CSambaLogging&) = delete;
  CSambaLogging& operator=(const CSambaLogging&) = delete;

private:
  const std::shared_ptr<CSettings> m_settings;
  const bool m_extraLogging;
  const std::vector<CVariant> m_components;
};

//! Makes call on context as a call on a file already open (CallOnOpenFile()) or not (Call())
void MakeCall(CSmbContext& context, bool onOpenFile, const std::function<void(SMBCCTX*)>& call)
{
  if (onOpenFile)
    smb.CallOnOpenFile(context, call);
  else
    smb.Call(context, call);
}

//! Whether a call on one context is made while one on another is, each on a file already open or not
bool CallsOnTwoContextsAtOnce(CSmbContext& first,
                              CSmbContext& second,
                              bool firstOnOpenFile = true,
                              bool secondOnOpenFile = true)
{
  std::promise<void> firstIn;
  std::promise<void> secondIn;
  auto secondEntered = secondIn.get_future();
  bool met = false;
  std::thread other{[&]
                    {
                      MakeCall(first, firstOnOpenFile,
                               [&](SMBCCTX*)
                               {
                                 firstIn.set_value();
                                 met = secondEntered.wait_for(std::chrono::seconds(1)) ==
                                       std::future_status::ready;
                               });
                    }};
  firstIn.get_future().wait();
  MakeCall(second, secondOnOpenFile, [&](SMBCCTX*) { secondIn.set_value(); });
  other.join();
  return met;
}
} // namespace

// libsmbclient isn't thread-safe: a call that names a path or sets up a session goes through state
// of the process's that it doesn't guard. Those calls are made one at a time, whatever their
// contexts, and the reads, writes and seeks of files already open at once, beside them too.
TEST(TestSMBCalls, OnlyTheReadsWritesAndSeeksOfOpenFilesAreMadeAtOnce)
{
  smb.Deinit();
  const CSambaLogging logging{false};
  {
    const CSmbContextLease first = smb.GetContext(CURL{"smb://openone/share/"});
    const CSmbContextLease second = smb.GetContext(CURL{"smb://opentwo/share/"});
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    if (!smb.HasThreadSupport())
      GTEST_SKIP() << "libsmbclient takes one call at a time here";
    EXPECT_FALSE(CallsOnTwoContextsAtOnce(*first, *second, false, false));
    EXPECT_TRUE(CallsOnTwoContextsAtOnce(*first, *second, true, true));
    EXPECT_TRUE(CallsOnTwoContextsAtOnce(*first, *second, true, false));
    EXPECT_TRUE(CallsOnTwoContextsAtOnce(*first, *second, false, true));
  }
  smb.Deinit();
}

// Samba formats what it logs in one buffer of the process's, without a lock: while it logs more than
// its errors, as Kodi's SMB component logging has it, even the reads of files open on different
// contexts are made one at a time, and at once again once no context logs so
TEST(TestSMBCalls, CallsAreMadeOneAtATimeWhileSambaLogs)
{
  smb.Deinit();
  {
    const CSambaLogging logging{true};
    const CSmbContextLease first = smb.GetContext(CURL{"smb://loggedone/share/"});
    const CSmbContextLease second = smb.GetContext(CURL{"smb://loggedtwo/share/"});
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    EXPECT_TRUE(smb.CallsOneAtATime());
    EXPECT_FALSE(CallsOnTwoContextsAtOnce(*first, *second));
  }
  smb.Deinit();

  if (!smb.HasThreadSupport())
    GTEST_SKIP() << "libsmbclient takes one call at a time here";
  const CSambaLogging logging{false};
  {
    const CSmbContextLease first = smb.GetContext(CURL{"smb://quietone/share/"});
    const CSmbContextLease second = smb.GetContext(CURL{"smb://quiettwo/share/"});
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    EXPECT_FALSE(smb.CallsOneAtATime());
    EXPECT_TRUE(CallsOnTwoContextsAtOnce(*first, *second));
  }
  smb.Deinit();
}

// A call waits for its turn without its context's lock, so that a call making room for a connection
// may evict from that context, rather than wait in vain while every other call waits for it
TEST(TestSMBCalls, ACallWaitingForItsTurnHoldsNoLockOfItsContext)
{
  smb.Deinit();
  const CSambaLogging logging{false};
  {
    const CSmbContextLease first = smb.GetContext(CURL{"smb://turnone/share/"});
    const CSmbContextLease second = smb.GetContext(CURL{"smb://turntwo/share/"});
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    if (!smb.HasThreadSupport())
      GTEST_SKIP() << "libsmbclient takes one call at a time here";
    std::promise<void> firstIn;
    std::promise<void> release;
    auto released = release.get_future();
    std::thread holder{[&]
                       {
                         smb.Call(*first,
                                  [&](SMBCCTX*)
                                  {
                                    firstIn.set_value();
                                    released.wait();
                                  });
                       }};
    firstIn.get_future().wait();
    std::atomic<bool> made{false};
    std::thread waiter{[&] { smb.Call(*second, [&](SMBCCTX*) { made = true; }); }};
    // long enough for the second call to be waiting for its turn
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_FALSE(made);
    {
      std::unique_lock<CCriticalSection> context(*second, std::try_to_lock);
      EXPECT_TRUE(context.owns_lock());
    }
    release.set_value();
    holder.join();
    waiter.join();
    EXPECT_TRUE(made);
  }
  smb.Deinit();
}

// Samba logs for the whole process once a context is made to log more than its errors: the reads,
// writes and seeks made beside other calls until then end first, and those that follow take turns
TEST(TestSMBCalls, ReadsMadeBesideOtherCallsEndBeforeSambaLogs)
{
  smb.Deinit();
  {
    const CSambaLogging quiet{false};
    const CSmbContextLease first = smb.GetContext(CURL{"smb://besideone/share/"});
    ASSERT_TRUE(first);
    if (!smb.HasThreadSupport())
      GTEST_SKIP() << "libsmbclient takes one call at a time here";
    std::promise<void> readIn;
    std::promise<void> release;
    auto released = release.get_future();
    std::thread reader{[&]
                       {
                         smb.CallOnOpenFile(*first,
                                            [&](SMBCCTX*)
                                            {
                                              readIn.set_value();
                                              released.wait();
                                            });
                       }};
    readIn.get_future().wait();
    const CSambaLogging logging{true};
    auto made = std::async(std::launch::async,
                           [] { return smb.GetContext(CURL{"smb://besidetwo/share/"}); });
    EXPECT_EQ(std::future_status::timeout, made.wait_for(std::chrono::milliseconds(200)));
    release.set_value();
    reader.join();
    const CSmbContextLease second = made.get();
    ASSERT_TRUE(second);
    EXPECT_TRUE(smb.CallsOneAtATime());
    EXPECT_FALSE(CallsOnTwoContextsAtOnce(*first, *second));
  }
  smb.Deinit();
}

TEST(TestSMBUrlEncode, HostNameIsEncoded)
{
  const CURL url("smb://kodi:secret@MEDIABOX/MEDIA/TEST");
  EXPECT_EQ(smb.URLEncode(url), "smb://kodi:secret@MEDIABOX/MEDIA/TEST");
}

TEST(TestSMBUrlEncode, FileNameIsEncoded)
{
  const CURL url("smb://MEDIABOX/MEDIA/TEST/01 Mr. Blue Sky.flac");
  EXPECT_EQ(smb.URLEncode(url), "smb://MEDIABOX/MEDIA/TEST/01%20Mr.%20Blue%20Sky.flac");
}

TEST(TestSMBUrlEncode, IPv6HostNameIsEncoded)
{
  const CURL url("smb://kodi:secret@[fd00::1]/MEDIA/TEST");
  EXPECT_EQ(smb.URLEncode(url), "smb://kodi:secret@fd00%3a%3a1/MEDIA/TEST");
}

TEST(TestSMBUrlEncode, IPv6HostNameWithPortIsEncoded)
{
  const CURL url("smb://[fd00::1]:445/MEDIA/TEST");
  EXPECT_EQ(smb.URLEncode(url), "smb://fd00%3a%3a1:445/MEDIA/TEST");
}

TEST(TestSMBUrlEncode, IPv6HostNameSubstitutedForAResolvedNameIsEncoded)
{
  CURL url("smb://kodi:secret@MEDIABOX/MEDIA/TEST");
  url.SetHostName("fd00::1");
  EXPECT_EQ(smb.URLEncode(url), "smb://kodi:secret@fd00%3a%3a1/MEDIA/TEST");
}
