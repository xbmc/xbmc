/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "InputActivity.h"

using namespace KODI::INPUT;

void CInputActivity::SetActive(bool active)
{
  if (!active)
    m_since.store(Clock::time_point::max());
  else
  {
    auto inactive = Clock::time_point::max();
    m_since.compare_exchange_strong(inactive, Clock::now());
  }
}

std::optional<CInputActivity::Clock::time_point> CInputActivity::ActiveSince() const
{
  const auto since = m_since.load();
  if (since == Clock::time_point::max())
    return std::nullopt;

  return since;
}
