/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI::UTILS::POSIX
{

/**
 * The limit of the process on file descriptor numbers, or -1 if it is
 * unknown. Not async-signal-safe: to be called before fork().
 */
long GetDescriptorLimit();

/**
 * Close every file descriptor from \p first upwards, in a child between
 * fork() and exec(). \p limit is what GetDescriptorLimit() returned before
 * fork().
 */
void CloseDescriptorsFrom(int first, long limit);

} // namespace KODI::UTILS::POSIX
