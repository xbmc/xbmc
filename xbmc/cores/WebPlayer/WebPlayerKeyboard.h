/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "web/WebTypes.h"

#include <memory>
#include <string>

namespace KODI::WEB
{
class CWebViewManager;

/*!
 * \brief Kodi's keyboard on the focused text field of the web player's page. It starts from what
 * the field holds, empty for a hidden field, whose text the first key then replaces; what is typed
 * replaces what the field holds at once, and the field is kept above the keys. A keyboard that is
 * open lives until its dialog closes, which may be after the player ended.
 */
class CWebPlayerKeyboard : public std::enable_shared_from_this<CWebPlayerKeyboard>
{
public:
  explicit CWebPlayerKeyboard(std::shared_ptr<CWebViewManager> manager);
  virtual ~CWebPlayerKeyboard() = default;

  /*!
   * \brief Open the keyboard on the focused field of the view, unless it is open.
   * \param page where the page is, in Kodi's GUI coordinates
   * \return false where Kodi's keyboard may not edit the field
   */
  bool Open(WebViewId view, const WebTextField& field, const CRect& page);

  //! Close the keyboard if it is open; what was typed stays in the field.
  void Close();

  //! Close the keyboard, and enter nothing more into the page.
  void End();

  bool IsOpen() const;

  // the dialog's life, on the thread that shows it
  void Covering(float coveredTop);
  void Typed(const std::string& text);
  void Closed(bool confirmed);

protected:
  //! Show Kodi's keyboard on a thread that may wait for it, which calls Covering() once, Typed()
  //! after every change and Closed() at its end.
  virtual void ShowDialog(const std::string& text, bool hidden, WebEnterKey enterKey);
  virtual void CloseDialog();

private:
  const std::shared_ptr<CWebViewManager> m_manager;
  mutable CCriticalSection m_section;
  WebViewId m_view{INVALID_WEB_VIEW};
  bool m_open{false};
  bool m_ended{false};
  std::string m_text;
  WebEnterKey m_enterKey{WebEnterKey::DONE};
  CRect m_page;
};

} // namespace KODI::WEB
