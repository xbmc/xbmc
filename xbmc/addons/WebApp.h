/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/Addon.h"
#include "addons/addoninfo/AddonType.h"

namespace ADDON
{

//! \brief A web app, whose pages keep their data in a storage profile outside its add-on data
class CWebApp : public CAddon
{
public:
  explicit CWebApp(const AddonInfoPtr& addonInfo) : CAddon(addonInfo, AddonType::WEBAPP) {}

  bool HasUserData() const override { return true; }
  void OnPostUnInstall(bool removeData) override;
};

} // namespace ADDON
