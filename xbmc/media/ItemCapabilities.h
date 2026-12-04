/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

class CFileItem;

namespace KODI::MEDIA
{

/*!
 * \brief A library feature an item may support.
 *
 * Every capability that changes stored data needs a profile that may write to the
 * databases (or the master user); only VARIANTS and EXTRAS don't.
 *
 * A capability states what the item is able to do. Transient state is left to the caller:
 * whether a library scan is running, whether a scraper is set for the item's source, the
 * item's current watched state or resume point, and database lookups such as whether
 * any TV show exists to link a movie to.
 */
enum class Capability
{
  PROGRESS, //!< Mark as watched or unwatched; play count stored after playback
  RESUME, //!< Store or reset a resume point
  USER_RATING, //!< Set the user rating
  EDIT_DETAILS, //!< Edit stored details such as the title or sort title
  CHOOSE_ART, //!< Choose the artwork
  REFRESH, //!< Look up the information again
  REMOVE, //!< Remove from the library
  MANAGE_SETS, //!< Change a movie's set, or a set's movies
  MANAGE_TAGS, //!< Add items to or remove them from a tag
  VARIANTS, //!< Show the versions of a movie
  MANAGE_VARIANTS, //!< Add, remove or change the versions of a movie
  EXTRAS, //!< Show the extras of a movie
  MANAGE_EXTRAS, //!< Add, remove or rename the extras of a movie
  LINK_TVSHOW, //!< Link a movie to a TV show, or unlink it
  SCAN_NEW_CONTENT, //!< Scan a TV show for new episodes
};

/*!
 * \brief Whether \p item supports \p capability for the current profile.
 *
 * An item the local video or music library holds has a database id and a path that is not a
 * plugin path. A video item's plugin path also counts when it is the item's library file or
 * folder.
 */
bool Can(const CFileItem& item, Capability capability);

/*!
 * \brief Whether \p item supports \p capability, for a user who may or may not write to the
 * databases.
 */
bool Can(const CFileItem& item, Capability capability, bool userCanWrite);

} // namespace KODI::MEDIA
