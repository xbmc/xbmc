/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstdint>
#include <vector>

// Protection signalling of ISO/IEC 23001-7 ('cenc', AES-CTR, and 'cbcs', AES-CBC with a
// pattern) for fragmented MP4 whose samples are still encrypted. FFmpeg's muxer writes it
// only when it encrypts itself.
namespace CENC
{
struct Subsample
{
  uint32_t clear{0};
  uint32_t encrypted{0};
};

struct SampleInfo
{
  //! False for a clear sample of a protected track; it has no key ID and no IV.
  bool encrypted{true};
  //! 'cbcs' instead of 'cenc'. Its IV is not stored with the sample.
  bool cbcs{false};
  uint8_t cryptBlocks{0};
  uint8_t skipBlocks{0};
  std::array<uint8_t, 16> kid{};
  std::array<uint8_t, 16> iv{};
  uint32_t size{0};
  //! Empty: the whole sample is encrypted.
  std::vector<Subsample> subsamples;
};

/*!
 * \brief Add the protection signalling to the boxes of one track.
 *
 * A moov gets its sample entry renamed (encv or enca) with a sinf box. A moof whose
 * samples are not protected the way the moov says gets a sample group that tells how
 * they are, or that they are clear. It gets senc, saio and saiz boxes for what is stored
 * with each sample; the data offset of its trun moves with them.
 *
 * \param bytes whole top-level boxes, as one write of the muxer returns them
 * \param samples the samples not yet seen in a moof, in order; those of a moof are taken
 *                off
 * \param track what the moov says of the samples: the scheme and the key ID are given,
 *              the rest is taken from the first encrypted sample if a moov comes with one
 * \return false if the boxes are not what the muxer writes for a single track
 */
bool Protect(std::vector<uint8_t>& bytes,
             std::vector<SampleInfo>& samples,
             bool video,
             SampleInfo& track);
} // namespace CENC
