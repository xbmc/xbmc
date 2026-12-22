/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

#include <optional>
#include <string>

namespace ADDON
{
class IAddon;
}

namespace KODI::WEB
{

//! \brief The add-on that installs the Widevine CDM for the web apps that import it
constexpr const char* INPUTSTREAMHELPER = "script.module.inputstreamhelper";

//! \brief The directory inputstream.adaptive loads the Widevine CDM from, empty without one
std::string WidevineCdmDirectory();

/*!
 * \brief The Widevine CDM installed in \p directory: the name, size and time of modification of
 * every file in it, sorted by name, so that any of them added, removed or replaced differs;
 * empty where the directory is empty, unknown or unreadable.
 */
std::string WidevineCdmIn(const std::string& directory);

/*!
 * \brief Whether inputstreamhelper is to offer the Widevine CDM before the web app opens, where the
 * engine takes the CDM from Kodi: the app's view gets encrypted media, the app imports
 * inputstreamhelper, which is enabled, and no CDM is installed.
 */
bool WebAppWantsCdm(const ADDON::IAddon& webapp, const WebViewSetup& setup);

/*!
 * \brief What the engine add-on \p addonId at \p addonVersion reported last, so that Kodi knows it
 * before the engine starts again; nothing for another add-on or version, or where \p file holds
 * no report.
 */
std::optional<WebEngineAbilities> LoadEngineAbilities(const std::string& file,
                                                      const std::string& addonId,
                                                      const std::string& addonVersion);

//! Keep the report of the engine add-on \p addonId at \p addonVersion in \p file, in place of an
//! earlier one.
void SaveEngineAbilities(const std::string& file,
                         const std::string& addonId,
                         const std::string& addonVersion,
                         const WebEngineAbilities& abilities);

} // namespace KODI::WEB
