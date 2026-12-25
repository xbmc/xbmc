/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogWebKeyboard.h"

#include "ServiceBroker.h"
#include "guilib/GUIControl.h"
#include "guilib/WindowIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <mutex>
#include <utility>

using namespace KODI::WEB;

namespace
{
constexpr int CTL_GROUP_KEYS = 9100;
constexpr int CTL_BUTTON_OK = 300;

std::string LabelFor(WebEnterKey enterKey)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  switch (enterKey)
  {
    case WebEnterKey::ENTER:
      return strings.Get(12321);
    case WebEnterKey::DONE:
      return strings.Get(20177);
    case WebEnterKey::GO:
      return strings.Get(40282);
    case WebEnterKey::NEXT:
      return strings.Get(209);
    case WebEnterKey::PREVIOUS:
      return strings.Get(210);
    case WebEnterKey::SEARCH:
      return strings.Get(137);
    case WebEnterKey::SEND:
      return strings.Get(40283);
  }
  return {};
}
} // unnamed namespace

CGUIDialogWebKeyboard::CGUIDialogWebKeyboard()
  : CGUIDialogKeyboardGeneric(WINDOW_DIALOG_WEB_KEYBOARD, "DialogWebKeyboard.xml")
{
}

float CGUIDialogWebKeyboard::GetCoveredTop()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  std::unique_lock lock(gfx);
  const CGUIControl* keys = GetControl(CTL_GROUP_KEYS);
  if (!keys)
    return static_cast<float>(gfx.GetHeight());

  gfx.SetScalingResolution(m_coordsRes, m_needsScaling);
  return gfx.ScaleFinalYCoord(keys->GetXPosition(), keys->GetYPosition());
}

// The modal call returns on its thread only after the GUI thread ended the dialog, by which time
// another session may have started, so the callbacks end with the dialog.
void CGUIDialogWebKeyboard::ShowAndEdit(const std::string& text,
                                        bool hidden,
                                        WebEnterKey enterKey,
                                        std::function<void(const std::string&)> typed,
                                        std::function<void(bool confirmed)> closed)
{
  m_enterKey = enterKey;
  m_typed = std::move(typed);
  m_closed = std::move(closed);
  std::string result;
  ShowAndGetInput(OnTyped, text, result, "", hidden);
}

void CGUIDialogWebKeyboard::OnInitWindow()
{
  CGUIDialogKeyboardGeneric::OnInitWindow();
  SetControlLabel(CTL_BUTTON_OK, LabelFor(m_enterKey));
}

void CGUIDialogWebKeyboard::OnDeinitWindow(int nextWindowID)
{
  CGUIDialogKeyboardGeneric::OnDeinitWindow(nextWindowID);
  m_typed = nullptr;
  const std::function<void(bool)> closed = std::exchange(m_closed, nullptr);
  if (closed)
    closed(IsConfirmed());
}

void CGUIDialogWebKeyboard::OnTyped(CGUIKeyboard* keyboard, const std::string& text)
{
  auto* dialog = static_cast<CGUIDialogWebKeyboard*>(keyboard);
  if (dialog->m_typed)
    dialog->m_typed(text);
}
