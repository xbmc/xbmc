/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/posix/utils/FileHandle.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace KODI::WEB
{

/*!
 * \brief Put a body of a channel message into a memfd sealed against every change.
 * \return the memfd, invalid if it could not be made
 */
KODI::UTILS::POSIX::CFileHandle WriteWebChannelBody(std::string_view body);

/*!
 * \brief Read a body of a channel message from a memfd the engine sent with the body's size.
 * \return the body, std::nullopt if the memfd holds less
 */
std::optional<std::string> ReadWebChannelBody(int fd, uint64_t size);

} // namespace KODI::WEB
