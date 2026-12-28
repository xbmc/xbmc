/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebEngineProgram.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <sys/types.h>
#include <unistd.h>

namespace KODI
{
namespace UTILS
{
namespace POSIX
{

//! The first descriptor inherited by a POSIX engine program.
inline constexpr int FIRST_INHERITED_DESCRIPTOR = STDERR_FILENO + 1;

/*!
 * \brief The posix start of a web engine's program: fork and exec, the
 * endpoints inherited from FIRST_INHERITED_DESCRIPTOR and every other
 * descriptor closed; on Linux the program's end is watched on a pidfd and
 * reported to the observer
 */
class CWebEngineProgramPosix : public WEB::IWebEngineProgram
{
public:
  explicit CWebEngineProgramPosix(WEB::IWebEngineProgramObserver& observer);
  ~CWebEngineProgramPosix() override;

  void Start(std::string program,
             std::vector<std::string> env,
             const std::vector<int>& endpoints) override;
  void Terminate() override;
  bool FilesReplaced() override;

private:
  class CExitWatch;

  WEB::IWebEngineProgramObserver& m_observer;
  std::atomic<pid_t> m_pid{-1};
  std::mutex m_pidMutex;
  std::atomic<bool> m_terminating{false};
  int m_pidFd{-1};
  int m_wakeFd{-1};
  std::unique_ptr<CExitWatch> m_watch;
};

} // namespace POSIX
} // namespace UTILS
} // namespace KODI
