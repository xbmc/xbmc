/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/IAnnouncer.h"

#include <string>

class CVariant;

namespace JSONRPC
{
  class IJSONRPCAnnouncer : public ANNOUNCEMENT::IAnnouncer
  {
  public:
    ~IJSONRPCAnnouncer() override = default;

  protected:
    //! \return the notification for \p announcement, or nothing when clients do not receive it: one
    //! the service description does not declare, other than an Other announcement
    static std::string AnnouncementToJSONRPC(const ANNOUNCEMENT::Announcement& announcement,
                                             bool compactOutput);

  private:
    /*!
   \brief Sends a playback event that is only a change of speed or time as the player's
   OnPropertiesChanged, carrying what changed.

   The announcement keeps its name inside Kodi, where components react to it.
   */
    static void AsPropertiesChanged(const ANNOUNCEMENT::Announcement& announcement,
                                    std::string& method,
                                    CVariant& data);

    /*!
   \brief Sends a library item's announcement as the item's own notification: an update as its
   OnItemAdded when it adds the item and otherwise as its OnItemPropertiesChanged, carrying the
   properties it names under the names GetItemProperties answers with, when it names any, and a
   removal as its OnItemRemoved.

   The announcement keeps its name inside Kodi, where components react to it.

   \return false for an announcement about no item of the library, which is not sent
   */
    static bool AsItemNotification(const ANNOUNCEMENT::Announcement& announcement,
                                   std::string& method,
                                   CVariant& data);
  };
} // namespace JSONRPC
