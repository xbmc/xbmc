/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>
#include <string_view>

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
 * whether a library scan is running, the item's current watched state or resume point, and
 * database lookups such as whether any TV show exists to link a movie to.
 */
enum class Capability
{
  PROGRESS, //!< Finished marks; play count stored after playback
  MARK_FINISHED, //!< Mark as finished, such as "Mark as watched"
  MARK_UNFINISHED, //!< Mark as unfinished, such as "Mark as unwatched"
  RESUME, //!< Resume; resume point stored after playback
  CLEAR_POSITION, //!< Reset the resume point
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
 * \brief The capability a skin names, e.g. "UserRating" for USER_RATING: its name without
 * underscores, in any case, except that REMOVE is "Delete". Empty for any other text.
 */
std::optional<Capability> CapabilityFromName(std::string_view name);

//! \brief Whether Can() may wait for what it can't answer from memory, such as whether a folder has
//! a scraper.
enum class Lookup
{
  //! Look it up on the calling thread
  WAIT,
  //! Answer no until a lookup in the background knows, for callers that ask on every frame
  IN_BACKGROUND,
};

/*!
 * \brief The main capability that \p capability belongs to, e.g. PROGRESS for MARK_FINISHED.
 * An item supports a sub-capability only if it supports its main capability. Empty for a main
 * capability.
 */
std::optional<Capability> MainOf(Capability capability);

/*!
 * \brief Whether \p item supports \p capability for the current profile.
 *
 * An item the local video or music library holds has a database id and a path that is not a
 * plugin path. A video item's plugin path also counts when it is the item's library file or
 * folder.
 */
bool Can(const CFileItem& item, Capability capability, Lookup lookup = Lookup::WAIT);

/*!
 * \brief Whether \p item supports \p capability, for a user who may or may not write to the
 * databases.
 */
bool Can(const CFileItem& item,
         Capability capability,
         bool userCanWrite,
         Lookup lookup = Lookup::WAIT);

} // namespace KODI::MEDIA
