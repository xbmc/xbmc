/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDTitleFollower.h"

CDVDTitleFollower::CDVDTitleFollower(int titleSet, const std::vector<unsigned int>& programChains)
  : m_titleSet(titleSet),
    m_programChains(programChains.begin(), programChains.end())
{
}

bool CDVDTitleFollower::OnCell(int programChain, int cell)
{
  if (!m_programChains.contains(programChain))
    return false;

  const bool isNew{m_played.insert(programChain).second};
  return isNew || cell > 1;
}
