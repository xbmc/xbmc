/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"
#include "web/WebTypes.h"

namespace KODI::WEB
{

/*!
 * \brief The bar shown over the page of the web player: its title and address, history
 * navigation, reload and closing the page
 */
class CGUIDialogWebOSD : public CGUIDialog
{
public:
  CGUIDialogWebOSD();

  bool OnAction(const CAction& action) override;
  bool OnMessage(CGUIMessage& message) override;
  void FrameMove() override;

protected:
  void OnInitWindow() override;

private:
  void UpdateControls(bool force);

  WebViewId m_view{INVALID_WEB_VIEW};
  WebNavigationState m_shown;
};

} // namespace KODI::WEB
