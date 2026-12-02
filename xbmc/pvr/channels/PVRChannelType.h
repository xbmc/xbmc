/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace PVR
{

//! What a channel, or a group of channels, carries
enum class ChannelType
{
  TV,
  RADIO,
};

struct ChannelTypeName
{
  ChannelType type;
  const char* name;
};

//! Each channel type and its name in the interfaces
inline constexpr std::array<ChannelTypeName, 2> CHANNEL_TYPE_NAMES{{
    {ChannelType::TV, "tv"},
    {ChannelType::RADIO, "radio"},
}};

constexpr ChannelType ChannelTypeOf(bool isRadio)
{
  return isRadio ? ChannelType::RADIO : ChannelType::TV;
}

//! A channel type's name in the interfaces: "tv" or "radio"
constexpr const char* NameOf(ChannelType type)
{
  return std::ranges::find(CHANNEL_TYPE_NAMES, type, &ChannelTypeName::type)->name;
}

//! The channel type a name names, if it names one
inline std::optional<ChannelType> ChannelTypeFromName(std::string_view name)
{
  const auto it = std::ranges::find_if(CHANNEL_TYPE_NAMES, [name](const ChannelTypeName& entry)
                                       { return name == entry.name; });
  if (it == CHANNEL_TYPE_NAMES.end())
    return std::nullopt;
  return it->type;
}

} // namespace PVR
