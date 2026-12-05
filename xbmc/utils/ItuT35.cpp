/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ItuT35.h"

#include <algorithm>
#include <array>
#include <memory>

extern "C"
{
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
}

namespace
{
constexpr uint8_t COUNTRY_UNITED_STATES{0xB5};
constexpr uint16_t PROVIDER_ATSC{0x0031};
constexpr uint16_t PROVIDER_DOLBY{0x003B};
constexpr uint16_t PROVIDER_SAMSUNG{0x003C};

// The bytes after each provider's code that identify the kind of message
constexpr std::array<uint8_t, 4> ATSC_GA94{'G', 'A', '9', '4'};
constexpr std::array<uint8_t, 3> SAMSUNG_HDR10PLUS{0x00, 0x01, 0x04};
constexpr std::array<uint8_t, 4> DOLBY_VISION_METADATA{0x00, 0x00, 0x08, 0x00};
} // namespace

namespace KODI::UTILS::BITSTREAM
{
T35Message ReadT35(std::span<const uint8_t> data)
{
  T35Message message;
  if (data.empty())
    return message;

  // All the kinds read are of the United States, so a country code extension (0xFF) is of none
  message.countryCode = data[0];
  if (message.countryCode != COUNTRY_UNITED_STATES || data.size() < 3)
    return message;

  message.providerCode = static_cast<uint16_t>(data[1] << 8 | data[2]);
  const std::span<const uint8_t> rest{data.subspan(3)};
  const auto identify{[&message, rest](std::span<const uint8_t> identifier, T35Kind kind)
                      {
                        if (rest.size() < identifier.size() ||
                            !std::ranges::equal(rest.first(identifier.size()), identifier))
                          return false;
                        message.kind = kind;
                        message.payload = rest.subspan(identifier.size());
                        return true;
                      }};

  switch (message.providerCode)
  {
    case PROVIDER_ATSC:
      identify(ATSC_GA94, T35Kind::ATSC_A53);
      break;
    case PROVIDER_SAMSUNG:
      if (identify(SAMSUNG_HDR10PLUS, T35Kind::HDR10_PLUS) && !message.payload.empty())
        message.applicationVersion = message.payload[0];
      break;
    case PROVIDER_DOLBY:
      identify(DOLBY_VISION_METADATA, T35Kind::DOLBY_VISION);
      break;
    default:
      break;
  }
  return message;
}

bool Hdr10PlusParses(const T35Message& message)
{
  if (message.kind != T35Kind::HDR10_PLUS || message.payload.empty())
    return false;

  size_t size{0};
  const std::unique_ptr<AVDynamicHDRPlus, decltype(&av_free)> metadata{
      av_dynamic_hdr_plus_alloc(&size), &av_free};
  return metadata && av_dynamic_hdr_plus_from_t35(metadata.get(), message.payload.data(),
                                                  message.payload.size()) >= 0;
}
} // namespace KODI::UTILS::BITSTREAM
