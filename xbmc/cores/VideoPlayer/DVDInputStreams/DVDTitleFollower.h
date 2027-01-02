/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <set>
#include <vector>

/*!
 \brief Follows the playing of one title of a DVD, to tell when it has ended.

 A DVD doesn't say so. The last cell of a title is followed by whatever the disc's commands ask for
 then, be it a menu, another title or the same one over again. So the title has ended once what
 plays is no part of it, or is a program chain it has played already.

 The title libdvdnav names as playing isn't gone by, as it is the first of those sharing a program
 chain, and none where a program is past the last chapter's first.
 */
class CDVDTitleFollower
{
public:
  /*!
   \param titleSet the title set the title is in
   \param programChains the numbers of the program chains of the title set that the title plays
   */
  CDVDTitleFollower(int titleSet, const std::vector<unsigned int>& programChains);

  //! \brief Playback was moved, as by a seek, so may play again what it has played.
  void OnMoved() { m_played.clear(); }

  /*!
   \brief What plays next is in this title set.
   \param isMenu whether it is one of the title set's menus, or the disc's, rather than a title
   \return whether it is part of the title
   */
  bool OnTitleSet(int titleSet, bool isMenu) const { return !isMenu && titleSet == m_titleSet; }

  /*!
   \brief A cell plays next.
   \param programChain the number of its program chain in the title set
   \param cell its number in the program chain, from 1
   \return whether it is part of the title, and not the title over again
   */
  bool OnCell(int programChain, int cell);

private:
  int m_titleSet;
  std::set<int> m_programChains;
  //! The program chains played since playback was last moved
  std::set<int> m_played;
};
