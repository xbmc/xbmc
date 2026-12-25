/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace KODI::WEB
{

/*!
 * A document-start script for every frame that reports the field taking text that has the focus in
 * the frame's document whenever it or what it holds changes, and a tap or click on it, as a page
 * request marked with \p prompt, see WebViewSetup::pageRequestPrompt. A field taking text is an
 * input element of a type that takes text, a textarea or an editable element. What a hidden field
 * holds is never reported.
 */
std::string TextFocusReportScript(const std::string& prompt);

/*!
 * \brief Read a report of the script of TextFocusReportScript().
 * \param field set to the field with the focus, to nothing where no field has it
 * \return whether \p body is such a report; \p field is left as it is for any other page request
 */
bool ParseTextFocusReport(std::string_view body,
                          std::optional<WebTextField>& field,
                          std::optional<size_t>* refusedSize = nullptr);

//! A script for a view's main frame that replaces what the field with the focus holds, in the main
//! frame or in a frame of its origin, as typing \p text would.
std::string TextEntryScript(const std::string& text);

//! A script for a view's main frame that gives the focus to the next (true) or previous (false)
//! field taking text, after or before the field with the focus, in the main frame or in a frame of
//! its origin; none where there is no such field.
std::string TextFieldStepScript(bool forward);

//! A script for a view's main frame that scrolls the field with the focus, in the main frame or in a
//! frame of its origin, so that one field's height stays above \p coveredTop, a fraction of the
//! page's height from its top.
std::string TextFieldAboveScript(float coveredTop);

} // namespace KODI::WEB
