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
#include <string_view>
#include <vector>

namespace KODI::WEB
{

constexpr const char* KEY_SYSTEM_WIDEVINE = "com.widevine.alpha";
constexpr const char* KEY_SYSTEM_PLAYREADY = "com.microsoft.playready";
constexpr const char* KEY_SYSTEM_WISEPLAY = "com.huawei.wiseplay";
constexpr const char* KEY_SYSTEM_FAIRPLAY = "com.apple.fairplay";
constexpr const char* KEY_SYSTEM_CLEARKEY = "org.w3.clearkey";

/*!
 * \brief A document-start script for the main frame that asks the engine which of the key systems
 * above the document can use, and reports them as a page request marked with \p prompt, see
 * WebViewSetup::pageRequestPrompt, and with \p secret. It takes the engine's functions before the
 * page's scripts run, so that the page cannot change the answer.
 */
std::string KeySystemsProbeScript(const std::string& prompt, const std::string& secret);

//! \brief A document-start script for every frame that takes the API of encrypted media, standard
//! and prefixed, from the pages, see WebViewSetup::encryptedMedia
const std::string& WithheldEncryptedMediaScript();

/*!
 * \brief The key systems a report of the script of KeySystemsProbeScript() names; names of other
 * key systems are left out, and \p keySystems holds no value for a report without \p secret.
 * \return false if \p body is no such report
 */
bool ParseKeySystemsReport(std::string_view body,
                           const std::string& secret,
                           std::optional<std::vector<WebKeySystem>>& keySystems);

} // namespace KODI::WEB
