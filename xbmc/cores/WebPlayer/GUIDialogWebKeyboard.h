/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/GUIDialogKeyboardGeneric.h"
#include "web/WebTypes.h"

#include <functional>
#include <string>

namespace KODI::WEB
{

/*!
 * \brief Kodi's keyboard for a text field of a web page: the keys along the bottom of the screen,
 * the page's own field showing what is typed
 */
class CGUIDialogWebKeyboard : public CGUIDialogKeyboardGeneric
{
public:
  CGUIDialogWebKeyboard();

  /*!
   * \brief Top edge of the screen area the keys cover, in Kodi's GUI coordinates; the GUI's height
   * when the skin does not say
   */
  float GetCoveredTop();

  /*!
   * \brief Show the keyboard and return once it closed.
   * \param typed called with all the keyboard holds after every change
   * \param closed called on Kodi's GUI thread as the keyboard closes, with whether its confirm key
   *        confirmed it, after which neither is called
   */
  void ShowAndEdit(const std::string& text,
                   bool hidden,
                   WebEnterKey enterKey,
                   std::function<void(const std::string&)> typed,
                   std::function<void(bool confirmed)> closed);

protected:
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;

private:
  static void OnTyped(CGUIKeyboard* keyboard, const std::string& text);

  WebEnterKey m_enterKey{WebEnterKey::DONE};
  std::function<void(const std::string&)> m_typed;
  std::function<void(bool confirmed)> m_closed;
};

} // namespace KODI::WEB
