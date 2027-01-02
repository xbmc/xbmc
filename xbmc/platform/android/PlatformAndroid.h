/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/lib/ISettingsHandler.h"

#include "platform/posix/PlatformPosix.h"

class CPlatformAndroid : public CPlatformPosix, public ISettingsHandler
{
  public:
    /**\brief C'tor */
    CPlatformAndroid() = default;

    /**\brief D'tor */
    ~CPlatformAndroid() override = default;

    bool InitStageOne() override;
    bool InitStageThree() override;
    void DeinitStageThree() override;
    void PlatformSyslog() override;

    // implementation of ISettingsHandler
    void OnSettingsLoaded() override;
};
