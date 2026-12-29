/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <functional>

namespace KODI::MESSAGING::HELPERS
{
/*!
 * \brief Run something on the application thread once it processes its messages, without waiting
 * for it, also when called there
 */
void PostToAppThread(std::function<void()> work);
} // namespace KODI::MESSAGING::HELPERS
