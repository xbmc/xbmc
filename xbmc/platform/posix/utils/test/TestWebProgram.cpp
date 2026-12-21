/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "threads/Event.h"
#include "web/WebChannelStream.h"

#include "platform/posix/utils/FileHandle.h"
#include "platform/posix/utils/WebEngineChannelPosix.h"
#include "platform/posix/utils/WebEngineProgramPosix.h"

#include <filesystem>
#include <mutex>
#include <signal.h>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace KODI::UTILS::POSIX;
using namespace KODI::WEB;

namespace
{

class CExitedObserver : public IWebEngineProgramObserver
{
public:
  void OnProgramExited(int status) override
  {
    m_status = status;
    m_exited.Set();
  }

  CEvent m_exited;
  int m_status{-1};
};

class CChannelObserver : public KODI::WEB::IWebEngineChannelObserver
{
public:
  void OnEngineChannelMessage(unsigned int run, const WebChannelMessage& message) override
  {
    std::lock_guard lock(m_mutex);
    m_runs.push_back(run);
    m_messages.push_back({message.envelope, {message.bodies.begin(), message.bodies.end()}});
    m_message.Set();
  }
  void OnEngineChannelEnded(unsigned int run, bool violation) override
  {
    m_endedRuns.push_back(run);
    m_violation = violation;
    m_ended.Set();
  }

  struct Message
  {
    std::string envelope;
    std::vector<std::string> bodies;
  };
  std::mutex m_mutex;
  std::vector<Message> m_messages;
  std::vector<unsigned int> m_runs;
  std::vector<unsigned int> m_endedRuns;
  CEvent m_message;
  CEvent m_ended;
  bool m_violation{false};
};

bool WriteAll(int fd, const std::byte* data, size_t size)
{
  while (size > 0)
  {
    const ssize_t count = write(fd, data, size);
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      return false;
    data += count;
    size -= static_cast<size_t>(count);
  }
  return true;
}

std::optional<WebChannelMessage> ReadMessage(int fd, CWebChannelStream& stream)
{
  std::byte bytes[8192];
  while (true)
  {
    if (auto message = stream.Next())
      return message;
    const ssize_t count = read(fd, bytes, sizeof(bytes));
    if (count <= 0)
      return {};
    stream.Feed({bytes, static_cast<size_t>(count)});
  }
}

} // namespace

TEST(TestWebEngineChannelPosix, ExchangesMessagesInOrder)
{
  int fds[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
  CChannelObserver observer;
  CWebEngineChannelPosix channel(fds[0], 1, observer);
  ASSERT_TRUE(channel.Start());

  WebChannelMessage outgoing{"one", {"first"}};
  channel.Send(outgoing);
  outgoing = {"two", {"second"}};
  channel.Send(outgoing);
  CWebChannelStream stream;
  auto first = ReadMessage(fds[1], stream);
  ASSERT_TRUE(first);
  auto second = ReadMessage(fds[1], stream);
  ASSERT_TRUE(second);
  EXPECT_EQ(first->envelope, "one");
  EXPECT_EQ(second->envelope, "two");

  std::vector<std::byte> frame;
  ASSERT_TRUE(CWebChannelStream::Encode({"three", {"third"}}, frame));
  ASSERT_TRUE(WriteAll(fds[1], frame.data(), frame.size()));
  ASSERT_TRUE(observer.m_message.Wait());
  ASSERT_EQ(observer.m_messages.size(), 1u);
  EXPECT_EQ(observer.m_messages[0].envelope, "three");
  EXPECT_EQ(observer.m_messages[0].bodies[0], "third");
  close(fds[1]);
  ASSERT_TRUE(observer.m_ended.Wait());
  EXPECT_FALSE(observer.m_violation);
}

TEST(TestWebEngineChannelPosix, StreamsBodiesLargerThanTheSocketBuffer)
{
  int fds[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
  int size = 4096;
  ASSERT_EQ(setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)), 0);
  CChannelObserver observer;
  CWebEngineChannelPosix channel(fds[0], 1, observer);
  ASSERT_TRUE(channel.Start());
  const std::string body(1024 * 1024, 'x');
  channel.Send({"large", {body}});
  CWebChannelStream stream;
  auto received = ReadMessage(fds[1], stream);
  ASSERT_TRUE(received);
  ASSERT_EQ(received->bodies.size(), 1u);
  EXPECT_EQ(received->bodies[0], body);
  channel.Close();
  close(fds[1]);
}

TEST(TestWebEngineChannelPosix, DistinguishesBoundaryAndPartialFrameEnds)
{
  for (const bool partial : {false, true})
  {
    int fds[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    CChannelObserver observer;
    CWebEngineChannelPosix channel(fds[0], 1, observer);
    ASSERT_TRUE(channel.Start());
    std::vector<std::byte> frame;
    ASSERT_TRUE(CWebChannelStream::Encode({"end", {}}, frame));
    ASSERT_TRUE(WriteAll(fds[1], frame.data(), partial ? frame.size() - 1 : frame.size()));
    close(fds[1]);
    ASSERT_TRUE(observer.m_ended.Wait());
    EXPECT_EQ(observer.m_violation, partial);
  }
}

TEST(TestWebEngineChannelPosix, CloseWaitsForTheObserverThread)
{
  int fds[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
  CChannelObserver observer;
  CWebEngineChannelPosix channel(fds[0], 1, observer);
  ASSERT_TRUE(channel.Start());
  channel.Close();
  EXPECT_FALSE(observer.m_ended.Signaled());
  EXPECT_TRUE(observer.m_messages.empty());
  close(fds[1]);
}

TEST(TestWebEngineChannelPosix, KeepsLateMessagesOnTheirConnectionRun)
{
  int oldFds[2];
  int newFds[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, oldFds), 0);
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, newFds), 0);
  CChannelObserver observer;
  CWebEngineChannelPosix oldChannel(oldFds[0], 1, observer);
  ASSERT_TRUE(oldChannel.Start());
  CWebEngineChannelPosix newChannel(newFds[0], 2, observer);
  ASSERT_TRUE(newChannel.Start());

  std::vector<std::byte> frame;
  ASSERT_TRUE(CWebChannelStream::Encode({"late", {}}, frame));
  ASSERT_TRUE(WriteAll(oldFds[1], frame.data(), frame.size()));
  ASSERT_TRUE(observer.m_message.Wait());
  ASSERT_EQ(observer.m_runs.size(), 1u);
  EXPECT_EQ(observer.m_runs[0], 1u);

  oldChannel.Close();
  newChannel.Close();
  close(oldFds[1]);
  close(newFds[1]);
}

TEST(TestWebProgram, StartsAProgramWithItsEnvironmentAndAnInheritedDescriptor)
{
  int fds[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds), 0);
  // the program's stdout is the socket, so what it writes is readable on the end the test keeps
  const int savedStdout = dup(1);
  ASSERT_NE(savedStdout, -1);
  ASSERT_EQ(dup2(fds[0], 1), 1);

  CExitedObserver observer;
  CWebEngineProgramPosix program(observer);
  // the descriptor is inherited on 3 and is the program's stdout, so the write shows that
  // close-on-exec was lifted before exec
  const std::vector<std::string> env{"KODI_TEST=1", "PATH=/usr/bin"};
  program.Start("/usr/bin/env", env, {fds[0]});

  ASSERT_EQ(dup2(savedStdout, 1), 1);
  close(savedStdout);

  // the read ends when the program closes its side of the socket
  std::string written;
  char buffer[4096];
  ssize_t n = 0;
  while ((n = read(fds[1], buffer, sizeof(buffer))) > 0)
    written.append(buffer, static_cast<size_t>(n));
  ASSERT_GE(n, 0);
  close(fds[1]);

  ASSERT_TRUE(observer.m_exited.Wait());
  EXPECT_EQ(observer.m_status, 0);
  EXPECT_EQ(written, "KODI_TEST=1\nPATH=/usr/bin\n");
}

TEST(TestWebProgram, TerminatesAProgramWithSignalTerminate)
{
  int pipeFds[2];
  ASSERT_EQ(pipe(pipeFds), 0);
  // kept open so that the program blocks reading its stdin
  CFileHandle writeEnd(pipeFds[1]);
  const int savedStdin = dup(0);
  ASSERT_NE(savedStdin, -1);
  ASSERT_EQ(dup2(pipeFds[0], 0), 0);

  CExitedObserver observer;
  CWebEngineProgramPosix program(observer);
  program.Start("/usr/bin/cat", {}, {});
  program.Terminate();

  ASSERT_TRUE(observer.m_exited.Wait());
  EXPECT_EQ(observer.m_status, SIGTERM);

  ASSERT_EQ(dup2(savedStdin, 0), 0);
  close(savedStdin);
}

#if defined(TARGET_LINUX)
TEST(TestWebProgram, DetectsReplacedProgramFiles)
{
  std::string directory = (std::filesystem::temp_directory_path() / "web-program-XXXXXX").string();
  ASSERT_NE(mkdtemp(directory.data()), nullptr);
  const std::filesystem::path executable = std::filesystem::path(directory) / "cat";
  ASSERT_TRUE(std::filesystem::copy_file("/usr/bin/cat", executable));

  int input[2];
  int output[2];
  ASSERT_EQ(pipe(input), 0);
  ASSERT_EQ(pipe(output), 0);
  CFileHandle inputWrite(input[1]);
  CFileHandle outputRead(output[0]);
  const int savedStdin = dup(STDIN_FILENO);
  const int savedStdout = dup(STDOUT_FILENO);
  ASSERT_NE(savedStdin, -1);
  ASSERT_NE(savedStdout, -1);
  ASSERT_EQ(dup2(input[0], STDIN_FILENO), STDIN_FILENO);
  ASSERT_EQ(dup2(output[1], STDOUT_FILENO), STDOUT_FILENO);
  close(input[0]);
  close(output[1]);

  CExitedObserver observer;
  CWebEngineProgramPosix program(observer);
  EXPECT_FALSE(program.FilesReplaced());
  program.Start(executable.string(), {}, {});
  const int stdinResult = dup2(savedStdin, STDIN_FILENO);
  const int stdoutResult = dup2(savedStdout, STDOUT_FILENO);
  close(savedStdin);
  close(savedStdout);
  ASSERT_EQ(stdinResult, STDIN_FILENO);
  ASSERT_EQ(stdoutResult, STDOUT_FILENO);

  const char sent = 'x';
  char received;
  ASSERT_EQ(write(input[1], &sent, 1), 1);
  ASSERT_EQ(read(output[0], &received, 1), 1);
  ASSERT_EQ(received, sent);
  EXPECT_FALSE(program.FilesReplaced());
  ASSERT_TRUE(std::filesystem::remove(executable));
  EXPECT_TRUE(program.FilesReplaced());
  program.Terminate();
  ASSERT_TRUE(observer.m_exited.Wait());
  EXPECT_FALSE(program.FilesReplaced());
  EXPECT_TRUE(std::filesystem::remove(directory));
}
#endif

TEST(TestWebProgram, StartsAgainAfterAProgramExits)
{
  CExitedObserver observer;
  CWebEngineProgramPosix program(observer);

  program.Start("/usr/bin/true", {}, {});
  ASSERT_TRUE(observer.m_exited.Wait());
  EXPECT_EQ(observer.m_status, 0);

  observer.m_exited.Reset();
  program.Start("/usr/bin/true", {}, {});
  ASSERT_TRUE(observer.m_exited.Wait());
  EXPECT_EQ(observer.m_status, 0);
}

TEST(TestWebProgram, TerminatingAnExitedProgramDoesNotAffectAnotherProgram)
{
  CExitedObserver exitedObserver;
  CWebEngineProgramPosix exitedProgram(exitedObserver);
  exitedProgram.Start("/usr/bin/true", {}, {});
  ASSERT_TRUE(exitedObserver.m_exited.Wait());
  EXPECT_EQ(exitedObserver.m_status, 0);

  int pipeFds[2];
  ASSERT_EQ(pipe(pipeFds), 0);
  CFileHandle writeEnd(pipeFds[1]);
  const int savedStdin = dup(0);
  ASSERT_NE(savedStdin, -1);
  ASSERT_EQ(dup2(pipeFds[0], 0), 0);

  CExitedObserver secondObserver;
  CWebEngineProgramPosix secondProgram(secondObserver);
  secondProgram.Start("/usr/bin/cat", {}, {});
  exitedProgram.Terminate();
  EXPECT_FALSE(secondObserver.m_exited.Signaled());
  secondProgram.Terminate();
  ASSERT_TRUE(secondObserver.m_exited.Wait());
  EXPECT_EQ(secondObserver.m_status, SIGTERM);

  ASSERT_EQ(dup2(savedStdin, 0), 0);
  close(savedStdin);
}
