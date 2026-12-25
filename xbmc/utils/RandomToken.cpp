/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RandomToken.h"

#include "utils/StringUtils.h"
#include "utils/log.h"

#include <array>
#include <string_view>

#include <openssl/crypto.h>
#include <openssl/rand.h>

namespace
{
constexpr int TOKEN_BYTES = 16;
} // unnamed namespace

std::string KODI::UTILITY::RandomToken()
{
  return RandomToken(RAND_bytes);
}

std::string KODI::UTILITY::RandomToken(RandomBytesGenerator generate)
{
  std::array<unsigned char, TOKEN_BYTES> bytes{};
  if (generate(bytes.data(), TOKEN_BYTES) != 1)
  {
    CLog::Log(LOGERROR, "RandomToken: the random generator failed");
    return {};
  }
  return StringUtils::ToHexadecimal(
      std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

bool KODI::UTILITY::RandomTokenMatches(const std::string& token, const std::string& candidate)
{
  return !token.empty() && candidate.size() == token.size() &&
         CRYPTO_memcmp(token.data(), candidate.data(), token.size()) == 0;
}
