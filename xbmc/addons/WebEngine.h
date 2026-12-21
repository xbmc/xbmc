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

#include <memory>
#include <string>

namespace ADDON
{

/*!
 * \brief A web engine that shows Kodi's web pages, either a program Kodi starts, which the add-on
 * names for this platform, or the platform's own web view, which names no program.
 */
class CWebEngine : public CAddon
{
public:
  explicit CWebEngine(const AddonInfoPtr& addonInfo) : CAddon(addonInfo, AddonType::WEB_ENGINE) {}

  //! The program the add-on names for this platform (its `library_<platform>` entry point), found
  //! as a binary add-on's library is; empty where it names none or the program is not found.
  std::string ExecutablePath() const;
};

//! The engine the setting chooses, where installed and enabled; nullptr for none.
std::shared_ptr<CWebEngine> GetActiveWebEngine();

//! Where the setting's default is empty and one engine add-on is enabled, that one becomes it.
void SetDefaultWebEngine();

} // namespace ADDON
