/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace KODI::WEB
{

/*!
 * \brief A document-start script for every frame that reports whether a field taking text has the
 * focus in the frame's document, whenever that changes, as a page request marked with \p prompt,
 * see WebViewSetup::pageRequestPrompt. A field taking text is an input element of a type that
 * takes text, a textarea or an editable element.
 */
std::string TextFocusReportScript(const std::string& prompt);

//! Whether a field taking text has the focus, if \p body is a report of the script of
//! TextFocusReportScript(); nothing for any other page request.
std::optional<bool> ParseTextFocusReport(std::string_view body);

} // namespace KODI::WEB
