/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebEngineProgramPosix.h"

#include "Descriptors.h"
#include "threads/Thread.h"
#include "utils/log.h"

#include <cerrno>
#if defined(TARGET_LINUX)
#include <chrono>
#include <fstream>
#include <limits.h>
#include <memory>
#include <sstream>
#include <string_view>
#endif
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <signal.h>

#include <fcntl.h>
#if defined(TARGET_LINUX)
#include <poll.h>
#include <sys/syscall.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#if defined(TARGET_LINUX)
#include <sys/eventfd.h>
#endif

using namespace KODI::UTILS::POSIX;
using namespace KODI::WEB;

namespace
{

#if defined(TARGET_LINUX)
// proc_pid_exe(5) and proc_pid_maps(5) mark unlinked files with this suffix.
constexpr std::string_view DELETED_SUFFIX{" (deleted)"};
// proc_pid_maps(5) describes file-backed mappings by their pathname.
constexpr std::string_view MEMFD_PREFIX{"/memfd:"};
constexpr std::string_view SYSV_PREFIX{"/SYSV"};
constexpr std::string_view SHM_PREFIX{"/dev/shm/"};
constexpr std::string_view DEVICE_PREFIX{"/dev/"};

// a program blocked in teardown, e.g. on a stale network mount, is killed after this
constexpr std::chrono::seconds EXIT_TIMEOUT{25};

int SendSignal(int pidFd, int signal)
{
  return static_cast<int>(syscall(SYS_pidfd_send_signal, pidFd, signal, nullptr, 0));
}
#endif

} // unnamed namespace

#if defined(TARGET_LINUX)
class CWebEngineProgramPosix::CExitWatch : public CThread
{
public:
  CExitWatch(pid_t pid,
             int pidFd,
             int wakeFd,
             std::atomic<pid_t>& programPid,
             std::mutex& pidMutex,
             std::atomic<bool>& terminating,
             IWebEngineProgramObserver& observer)
    : CThread("webengineprogram"),
      m_pid(pid),
      m_pidFd(pidFd),
      m_wakeFd(wakeFd),
      m_programPid(programPid),
      m_pidMutex(pidMutex),
      m_terminating(terminating),
      m_observer(observer)
  {
  }

  void Process() override
  {
    int status = -1;
    for (;;)
    {
      struct pollfd fds[2] = {{m_pidFd, POLLIN, 0}, {m_wakeFd, POLLIN, 0}};
      const int result = poll(
          fds, 2,
          m_terminating ? static_cast<int>(std::chrono::milliseconds(EXIT_TIMEOUT).count()) : -1);
      if (result < 0 && errno != EINTR)
      {
        CLog::Log(LOGERROR, "CWebEngineProgramPosix: the exit watch failed: {}", strerror(errno));
        break;
      }
      if (result > 0 && (fds[0].revents & POLLIN))
        break;
      if (result == 0)
      {
        CLog::Log(LOGWARNING, "CWebEngineProgramPosix: program pid {} did not exit, killing it",
                  m_pid);
        SendSignal(m_pidFd, SIGKILL);
        break;
      }
      uint64_t count;
      while (read(m_wakeFd, &count, sizeof(count)) == sizeof(count))
      {
      }
    }

    {
      std::lock_guard lock(m_pidMutex);
      pid_t reaped;
      do
        reaped = waitpid(m_pid, &status, WNOHANG);
      while (reaped < 0 && errno == EINTR);
      if (reaped < 0)
        status = -1;
      m_programPid = -1;
    }

    CLog::Log(LOGINFO, "CWebEngineProgramPosix: program pid {} exited with status {}", m_pid,
              status);
    m_observer.OnProgramExited(status);
  }

private:
  pid_t m_pid;
  int m_pidFd;
  int m_wakeFd;
  std::atomic<pid_t>& m_programPid;
  std::mutex& m_pidMutex;
  std::atomic<bool>& m_terminating;
  IWebEngineProgramObserver& m_observer;
};
#endif

CWebEngineProgramPosix::CWebEngineProgramPosix(IWebEngineProgramObserver& observer)
  : m_observer(observer)
{
}

CWebEngineProgramPosix::~CWebEngineProgramPosix()
{
  if (m_pid > 0)
  {
    Terminate();
#if defined(TARGET_LINUX)
    // the watch reaps the program, killing it after the exit timeout when it is blocked
#else
    waitpid(m_pid, nullptr, 0);
    m_pid = -1;
#endif
  }
#if defined(TARGET_LINUX)
  if (m_watch)
    m_watch->StopThread(true);
  if (m_wakeFd >= 0)
  {
    close(m_wakeFd);
    m_wakeFd = -1;
  }
  if (m_pidFd >= 0)
    close(m_pidFd);
#endif
}

void CWebEngineProgramPosix::Start(std::string program,
                                   std::vector<std::string> env,
                                   const std::vector<int>& endpoints)
{
  if (m_pid > 0)
    return;

#if defined(TARGET_LINUX)
  if (m_watch)
  {
    m_watch->StopThread(true);
    m_watch.reset();
  }
  if (m_wakeFd >= 0)
  {
    close(m_wakeFd);
    m_wakeFd = -1;
  }
  if (m_pidFd >= 0)
  {
    close(m_pidFd);
    m_pidFd = -1;
  }
#endif

  m_terminating = false;

  // everything the child needs is prepared before fork(), only
  // async-signal-safe calls happen between fork() and exec
  std::vector<char*> envp;
  for (std::string& entry : env)
    envp.push_back(entry.data());
  envp.push_back(nullptr);

  std::vector<char*> args;
  args.push_back(program.data());
  args.push_back(nullptr);

  const long descriptorLimit = GetDescriptorLimit();
  const pid_t pid = fork();
  if (pid < 0)
  {
    CLog::Log(LOGERROR, "CWebEngineProgramPosix::{}: fork failed: {}", __FUNCTION__,
              strerror(errno));
    for (int fd : endpoints)
      close(fd);
    m_observer.OnProgramExited(-1);
    return;
  }
  if (pid == 0)
  {
    bool ready = true;
    for (size_t i = 0; i < endpoints.size() && ready; ++i)
    {
      const int fd = endpoints[i];
      const int target = FIRST_INHERITED_DESCRIPTOR + static_cast<int>(i);
      ready = fd == target ? fcntl(fd, F_SETFD, 0) == 0 : dup2(fd, target) == target;
    }
    if (ready)
    {
      CloseDescriptorsFrom(FIRST_INHERITED_DESCRIPTOR + static_cast<int>(endpoints.size()),
                           descriptorLimit);
      execve(args[0], args.data(), envp.data());
    }
    _exit(127);
  }

  for (int fd : endpoints)
    close(fd);

  m_pid = pid;
#if defined(TARGET_LINUX)
  m_pidFd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
  const int wakeFd = m_pidFd >= 0 ? eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK) : -1;
  if (m_pidFd < 0 || wakeFd < 0)
  {
    // a program whose exit goes unnoticed could never be replaced
    CLog::Log(LOGERROR, "CWebEngineProgramPosix::{}: the exit watch failed: {}", __FUNCTION__,
              strerror(errno));
    if (m_pidFd >= 0)
      SendSignal(m_pidFd, SIGKILL);
    {
      std::lock_guard lock(m_pidMutex);
      m_pid = -1;
    }
    waitpid(pid, nullptr, 0);
    if (m_pidFd >= 0)
      close(m_pidFd);
    m_pidFd = -1;
    m_observer.OnProgramExited(-1);
    return;
  }
  m_wakeFd = wakeFd;
  m_watch = std::make_unique<CExitWatch>(pid, m_pidFd, m_wakeFd, m_pid, m_pidMutex, m_terminating,
                                         m_observer);
  m_watch->Create();
#endif

  CLog::Log(LOGINFO, "CWebEngineProgramPosix::{}: started {} as pid {}", __FUNCTION__, program,
            pid);
}

void CWebEngineProgramPosix::Terminate()
{
  if (m_pid <= 0)
    return;

  if (m_pidFd >= 0)
    SendSignal(m_pidFd, SIGTERM);
#if !defined(TARGET_LINUX)
  else
    kill(m_pid, SIGTERM);
#endif
  m_terminating = true;
#if defined(TARGET_LINUX)
  if (m_wakeFd >= 0)
  {
    const uint64_t one = 1;
    write(m_wakeFd, &one, sizeof(one));
  }
#endif
}

bool CWebEngineProgramPosix::FilesReplaced()
{
#if defined(TARGET_LINUX)
  std::lock_guard lock(m_pidMutex);
  const pid_t pid = m_pid;
  if (pid <= 0)
    return false;

  const std::string procPath = "/proc/" + std::to_string(pid);
  char executable[PATH_MAX + DELETED_SUFFIX.size()];
  const ssize_t length = readlink((procPath + "/exe").c_str(), executable, sizeof(executable));
  if (length >= 0 && static_cast<size_t>(length) < sizeof(executable) &&
      std::string_view(executable, static_cast<size_t>(length)).ends_with(DELETED_SUFFIX))
    return true;

  std::ifstream maps(procPath + "/maps");
  std::string line;
  while (std::getline(maps, line))
  {
    std::istringstream entry(line);
    std::string address, permissions, offset, device, inode, path;
    if (!(entry >> address >> permissions >> offset >> device >> inode) || permissions.size() < 3 ||
        permissions[2] != 'x')
      continue;
    std::getline(entry >> std::ws, path);
    if (path.starts_with('/') && !path.starts_with(MEMFD_PREFIX) &&
        !path.starts_with(SYSV_PREFIX) && !path.starts_with(SHM_PREFIX) &&
        !path.starts_with(DEVICE_PREFIX) && path.ends_with(DELETED_SUFFIX))
      return true;
  }
#endif
  return false;
}
