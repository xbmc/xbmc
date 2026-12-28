/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <string>
#include <vector>

namespace KODI
{
namespace WEB
{

class IWebEngineProgramObserver
{
public:
  virtual ~IWebEngineProgramObserver() = default;

  /*!
   * \brief The program ended, or could not be started; status is -1 when
   * the end is unknown
   */
  virtual void OnProgramExited(int status) = 0;
};

/*!
 * \brief The start of a web engine's program, which runs in a process of its
 * own and whose end the start reports to its observer
 */
class IWebEngineProgram
{
public:
  virtual ~IWebEngineProgram() = default;

  /*!
   * \brief Start \p program with \p env, the descriptors of \p endpoints
   * inherited in order; their descriptor numbers are documented by the
   * platform's start; any thread
   */
  virtual void Start(std::string program,
                     std::vector<std::string> env,
                     const std::vector<int>& endpoints) = 0;

  /*!
   * \brief Ask the program to terminate: a signal first, then the kill of
   * the exit timeout; any thread
   */
  virtual void Terminate() = 0;

  //! Whether the running program's files have been replaced; any thread.
  virtual bool FilesReplaced() = 0;
};

/*!
 * \brief The environment of a program Kodi starts: \p inherited minus
 * WAYLAND_DISPLAY, WAYLAND_SOCKET and the names set in \p extra, plus the
 * entries of \p extra
 */
std::vector<std::string> BuildProgramEnvironment(char** inherited,
                                                 const std::map<std::string, std::string>& extra);

} // namespace WEB
} // namespace KODI
