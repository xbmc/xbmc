/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <string_view>

namespace KODI::WEB
{
//! JSON.stringify writes at most \u00XX, six bytes per UTF-16 code unit.
inline constexpr std::size_t JSON_BYTES_PER_UTF16_CODE_UNIT = 6;
//! RFC 9110 section 4.1 recommends support for URIs of at least 8000 octets.
inline constexpr std::size_t MAX_URL_BYTES = 8000;
//! A text field can hold a URL up to the URL bound.
inline constexpr std::size_t MAX_TEXT_FIELD_BYTES = MAX_URL_BYTES;
//! The title bound reuses the URL bound.
inline constexpr std::size_t MAX_TITLE_BYTES = MAX_URL_BYTES;
//! The marker identifying a focused text field report.
inline constexpr std::string_view REPORT_FOCUSED = "kodi-text-focus:1";
//! The size of the focused text field report marker.
inline constexpr std::size_t TEXT_FOCUS_MARKER_BYTES = REPORT_FOCUSED.size();
//! Fixed JSON: longest type (password/textarea/editable), enterKey previous, all flags false.
inline constexpr std::size_t TEXT_FOCUS_JSON_BYTES = 119;
//! The fixed report and the largest escaped text field.
inline constexpr std::size_t MAX_PAGE_REQUEST_BYTES =
    TEXT_FOCUS_MARKER_BYTES + TEXT_FOCUS_JSON_BYTES +
    JSON_BYTES_PER_UTF16_CODE_UNIT * MAX_TEXT_FIELD_BYTES;
inline constexpr std::size_t MAX_TEXT_FOCUS_REPORT_DEPTH = 1;
//! RFC 6265 section 6.1 recommends support for at least 50 cookies per domain.
inline constexpr std::size_t COOKIES_PER_DOMAIN = 50;
//! RFC 6265 section 6.1 recommends support for at least 4096 bytes per cookie.
inline constexpr std::size_t COOKIE_BYTES = 4096;
//! Each cookie name and value is joined by '='.
inline constexpr std::size_t COOKIE_NAME_VALUE_SEPARATOR_BYTES = 1;
//! Cookies in the header are separated by '; '.
inline constexpr std::size_t COOKIE_SEPARATOR_BYTES = 2;
//! One domain's cookies as name=value pairs separated by '; '.
inline constexpr std::size_t MAX_COOKIE_HEADER_BYTES =
    COOKIES_PER_DOMAIN * (COOKIE_BYTES + COOKIE_NAME_VALUE_SEPARATOR_BYTES) +
    (COOKIES_PER_DOMAIN - 1) * COOKIE_SEPARATOR_BYTES;
//! RFC 6838 section 4.2 limits each restricted name to 127 characters.
inline constexpr std::size_t MIME_TYPE_RESTRICTED_NAME_BYTES = 127;
//! A MIME type joins a type and subtype with '/'.
inline constexpr std::size_t MAX_MIME_TYPE_BYTES = 2 * MIME_TYPE_RESTRICTED_NAME_BYTES + 1;
} // namespace KODI::WEB
