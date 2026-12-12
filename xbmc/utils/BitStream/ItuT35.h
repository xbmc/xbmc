/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace KODI::UTILS::BITSTREAM
{
/*!
 * \brief The kinds of ITU-T T.35 message Kodi reads, told apart by their identifying bytes as
 * FFmpeg's decoders tell them apart (libavcodec/itut35.c)
 */
enum class T35Kind
{
  OTHER,
  ATSC_A53, //!< ATSC A/53 captions: United States, ATSC, user identifier "GA94"
  HDR10_PLUS, //!< SMPTE ST 2094-40: United States, Samsung, provider oriented code 1, application 4
};

struct T35Message
{
  uint8_t countryCode{0};
  uint16_t providerCode{0};
  T35Kind kind{T35Kind::OTHER};
  //! For HDR10_PLUS, its application version, when the message has that byte
  std::optional<uint8_t> applicationVersion;
  //! What follows the identifying bytes. For HDR10_PLUS, from the application version on, as
  //! av_dynamic_hdr_plus_from_t35() reads it. FFmpeg's decoders take no message without it.
  std::span<const uint8_t> payload;
};

/*!
 * \brief Reads user_data_registered_itu_t_t35: an SEI message of payload type 4, or the payload of
 * an AV1 metadata OBU of type ITU-T T.35, from its country code on
 */
T35Message ReadT35(std::span<const uint8_t> data);

//! What Hdr10PlusParses() finds of a message
enum class Hdr10PlusParse
{
  PARSES, //!< HDR10+ metadata libavutil reads
  REJECTED, //!< not HDR10+, or metadata libavutil rejects
  NO_MEMORY, //!< not known, as there was no memory for libavutil to read the metadata into
};

/*!
 * \brief Tells whether libavutil reads an HDR10+ message's payload, which FFmpeg's decoders
 * require of the metadata they take
 */
Hdr10PlusParse Hdr10PlusParses(const T35Message& message);
} // namespace KODI::UTILS::BITSTREAM
