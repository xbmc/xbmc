/*
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

// Synchronous only. References point into the caller's arguments.
struct SubtitleUpdate
{
  const std::string& path;
  int sequence;
  int startMs;
  int durationMs;
  const std::string& text;
};
