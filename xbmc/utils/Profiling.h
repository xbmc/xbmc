/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Markers for the Tracy profiler, see docs/PROFILING.md. They do nothing unless built with
// ENABLE_TRACY.

#include <cstring>

#if defined(HAS_TRACY)

#include <tracy/Tracy.hpp>

//! Measures the time from here to the end of the scope
#define KODI_PROFILE_ZONE(name) ZoneScopedN(name)
//! Adds a text to the zone of the current scope
#define KODI_PROFILE_ZONE_TEXT(text) ZoneText(text, std::strlen(text))
//! Marks the end of a frame
#define KODI_PROFILE_FRAME() FrameMark
//! Names the current thread
#define KODI_PROFILE_THREAD_NAME(name) tracy::SetThreadName(name)

#else

// The compiler checks the arguments, but does not evaluate them
#define KODI_PROFILE_ZONE(name) static_cast<void>(sizeof("" name))
#define KODI_PROFILE_ZONE_TEXT(text) static_cast<void>(sizeof(std::strlen(text)))
#define KODI_PROFILE_FRAME() static_cast<void>(0)
#define KODI_PROFILE_THREAD_NAME(name) static_cast<void>(sizeof(std::strlen(name)))

#endif
