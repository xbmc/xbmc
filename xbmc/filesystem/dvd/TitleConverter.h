/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <map>
#include <optional>
#include <vector>

namespace XFILE
{
struct ClipInfo;
struct PlaylistInformation;

namespace DVD
{
struct DiscInformation;
struct Title;
struct TitleSet;

/*!
 \brief The numbers of the program chains a title plays, in order, which are those its chapters are
 in. The chain that one names as next isn't taken, as it may only be where skipping past the last
 chapter leads (example The Famous Five (1978) DVD, where that chain has the episode's cells again,
 but leaves before playing them).
 */
std::vector<unsigned int> GetProgramChains(const TitleSet& titleSet, const Title& title);

/*!
 \brief When each part of a title plays, counted from the title's start.

 The disc counts from the start of a program chain, of which a title can play several. The angles of
 an angle block play at the same time.
 */
class CTitleTimeline
{
public:
  CTitleTimeline(const TitleSet& titleSet, const Title& title);

  std::chrono::milliseconds GetDuration() const { return m_duration; }

  //! \brief The start of each chapter, by its number. One that can't be played has none.
  const std::map<unsigned int, std::chrono::milliseconds>& GetChapters() const
  {
    return m_chapters;
  }

  //! \brief The number of the chapter playing at a time, or 0 for none.
  unsigned int GetChapter(std::chrono::milliseconds time) const;

  /*!
   \brief The start of a cell of a program chain, both numbered from 1.
   \return nothing where the title doesn't play it
   */
  std::optional<std::chrono::milliseconds> GetCellStart(unsigned int programChain,
                                                        unsigned int cell) const;

  struct Position
  {
    unsigned int programChain{0};
    //! Counted from the start of the program chain
    std::chrono::milliseconds time{0};
  };

  //! \brief What plays at a time, or nothing where that is past the title's end.
  std::optional<Position> GetPosition(std::chrono::milliseconds time) const;

private:
  struct Chain
  {
    unsigned int number{0};
    std::chrono::milliseconds start{0};
    std::vector<std::chrono::milliseconds> cells{};
  };

  std::chrono::milliseconds m_duration{0};
  //! In the order played
  std::vector<Chain> m_chains;
  std::map<unsigned int, std::chrono::milliseconds> m_chapters;
};

/*!
 \brief Describe the titles of a disc as CDiscDirectoryHelper takes the playlists of one, a title
 being the playlist of its number.

 A clip is a run of cells that every title plays whole and in the same order, so that titles playing
 the same video share its clips. It keeps to one program chain and to one video object (VOB), as an
 episode is usually one of its own. Of an angle block only the first angle is taken.

 A title whose title set could not be read is left out.
 */
std::vector<PlaylistInformation> ConvertTitles(const DiscInformation& disc);

/*!
 \brief Remove the 4:3 copy of a movie the disc also has in 16:9, as they are one presentation of it
 rather than two versions. Titles are taken to be copies only where they are long enough to be a
 movie, offer the same streams, and have the same chapters starting at about the same times.
 */
void RemoveAspectCopies(std::vector<PlaylistInformation>& titles);

/*!
 \brief Tell which titles are versions of a movie, for a scan to store without asking.

 Unlike a Blu-ray's, a DVD's extras have the resolution and languages of its movie, so a title nearly
 as long can as well be a documentary or another film. The versions on one side of a DVD play the
 same video but for the scenes they differ in, so one has to play most of the movie's, in order.
 That also leaves out the titles a copy protection adds, which play the movie's cells in disorder.
 \param titles the numbers of those that may be the movie, which is the first
 \param information of the disc's titles, by number
 \param clips those the titles play, by number
 \return the movie and its versions, in the order given
 */
std::vector<unsigned int> GetVersions(
    const std::vector<unsigned int>& titles,
    const std::map<unsigned int, PlaylistInformation>& information,
    const std::map<unsigned int, ClipInfo>& clips);
} // namespace DVD
} // namespace XFILE
