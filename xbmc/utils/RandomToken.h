/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

namespace KODI::UTILITY
{

//! A generator of random bytes as OpenSSL's RAND_bytes() is: it fills \p buffer with \p size bytes
//! and returns 1 on success.
using RandomBytesGenerator = int (*)(unsigned char* buffer, int size);

/*!
 * \brief 16 bytes from OpenSSL's cryptographically secure generator, RAND_bytes(), in lower-case
 * hexadecimal: 32 characters that need no escaping in JSON, JavaScript or a URL.
 * \return the token, empty where the generator fails
 */
std::string RandomToken();

//! RandomToken() with the bytes of \p generate.
std::string RandomToken(RandomBytesGenerator generate);

//! \p candidate is \p token, compared in a time that does not depend on where they differ; an
//! empty token matches nothing.
bool RandomTokenMatches(const std::string& token, const std::string& candidate);

} // namespace KODI::UTILITY
