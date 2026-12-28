/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "threads/Event.h"

#include "platform/posix/utils/FileHandle.h"
#include "platform/posix/utils/WebEngineProgramPosix.h"

#include <filesystem>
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

} // namespace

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
