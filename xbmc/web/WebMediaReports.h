/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace KODI::WEB
{

//! The message handler the script of MediaReportScript() posts to: on WebKit
//! window.webkit.messageHandlers.<name>, elsewhere window.<name>.
constexpr const char* MEDIA_REPORT_HANDLER = "kodimedia";

/*!
 * \brief A document-start script for every frame of a page that reports what its media elements
 * hold whenever that changes, for backends whose engine does not tell.
 *
 * It posts strings "<frame>:<state>", <frame> naming the document of one frame and <state> the
 * sum of 1 (pictures), 2 (sound) and 4 (playing), and "<frame>:gone" when the document goes.
 */
const std::string& MediaReportScript();

/*!
 * The media state of one view's page, from the reports of the script of MediaReportScript().
 */
class CWebMediaReports
{
public:
  //! Take one report; true if the page's state changed. A report of another form is ignored.
  bool Take(std::string_view report);

  const WebMediaState& State() const { return m_state; }

private:
  std::map<std::string, unsigned int, std::less<>> m_frames;
  WebMediaState m_state;
};

} // namespace KODI::WEB
