/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>

struct sockaddr;

namespace KODI::NETWORK
{
/*!
  \brief  IPv6/IPv4 compatible conversion of host IP address
  \param  struct sockaddr
  \return Function converts binary structure sockaddr to std::string.
          It can read sockaddr_in and sockaddr_in6, cast as (sockaddr*).
          IPv4 address is returned in the format x.x.x.x (where x is 0-255),
          IPv6 address is returned in its canonised form.
          On error (or no IPv6/v4 valid input) empty string is returned.
  */
std::string GetIpStr(const sockaddr* sa);

/*!
  \brief  convert prefix length of IPv4 address to IP mask representation
  \param  prefix length
  \return
  */
std::string GetMaskByPrefixLength(uint8_t prefixLength);
} // namespace KODI::NETWORK
