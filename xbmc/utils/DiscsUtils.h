/*
 *  Copyright (C) 2022 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

class CFileItem;

namespace UTILS
{
namespace DISCS
{

/*! \brief Abstracts a disc type
*/
enum class DiscType
{
  UNKNOWN, ///< the default value, the application doesn't know what the device is
  DVD, ///< dvd disc
  BLURAY ///< blu-ray disc
};

/*! \brief Abstracts the info the app knows about a disc (type, name, serial)
*/
struct DiscInfo
{
  /*! \brief The disc type, \sa DiscType */
  DiscType type{DiscType::UNKNOWN};
  /*! \brief The disc serial number */
  std::string serial;
  /*! \brief The disc label (equivalent to the mount point label) */
  std::string name;

  /*! \brief Check if the info is empty (e.g. after probing)
    \return true if the info is empty, false otherwise
  */
  bool empty() { return (type == DiscType::UNKNOWN && name.empty() && serial.empty()); }

  /*! \brief Clears all the DiscInfo members
  */
  void clear()
  {
    type = DiscType::UNKNOWN;
    name.clear();
    serial.clear();
  }
};

/*! \brief Try to probe the provided media path as a DVD
    \param mediaPath The disc mediapath (e.g. /dev/cdrom, D\://, etc)
    \return the DiscInfo for the given media path (might be an empty struct)
*/
DiscInfo ProbeDVDDiscInfo(const std::string& mediaPath);

/*! \brief Find what type of disc a disc image holds. The image is mounted to be probed, unless the
    disc or directory cache tells.
    \param path The path of the image
    \return the type, or DiscType::UNKNOWN if the path is not a disc image or it can't be probed
*/
DiscType GetDiscImageType(const std::string& path);

/*! \brief Get the disc url of a title of the disc that a path is on, by its number.
    \param path The path of a disc's file, or a disc url
    \param title The number of a dvd's title, or of a bluray's playlist
    \return the url, which is empty if there is no such disc, or it can't have a title so numbered: a
    dvd's are 1 to 99, while an nfo may be that of a bluray it has taken the place of
    \sa GetDiscUrl
*/
std::string GetDiscTitleUrl(const std::string& path, int title);

/*! \brief Get the url of the disc that a path is on, whose titles or playlists can be listed and
    played. An image is probed for the type of disc it holds.
    \param path The path of a disc's file, or a disc url
    \return the url, which is empty if there is no such disc, or an image can't be probed
    \sa URIUtils::GetDiscPath
*/
std::string GetDiscUrl(const std::string& path);

/*! \brief Probe a FileItem to see it is a bluray disc image
    \param item The FileItem to probe
    \return true if the item is a bluray disc image, false otherwise
*/
bool IsBlurayDiscImage(const CFileItem& item);

/*! \brief Probe a FileItem to see it is a bluray disc image
    \param path The path to probe
    \return true if the item is a bluray disc image, false otherwise
*/
bool IsBlurayDiscImage(const std::string& path);

} // namespace DISCS
} // namespace UTILS
