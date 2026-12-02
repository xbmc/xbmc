/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <ranges>
#include <vector>

class CCaptionBlock
{
public:
  explicit CCaptionBlock(int size) : m_pts(0.0), m_data(size) {}
  double m_pts;
  std::vector<uint8_t> m_data;
};

/*!
 * \brief Moves the caption blocks of \p from to the end of \p to, last block first, and empties
 * \p from
 */
inline void MoveCaptionBlocks(std::vector<CCaptionBlock>& from, std::vector<CCaptionBlock>& to)
{
  std::ranges::move(std::views::reverse(from), std::back_inserter(to));
  // std::ranges::move leaves the moved-from blocks in place
  from.clear();
}
