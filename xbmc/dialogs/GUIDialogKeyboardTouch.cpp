/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogKeyboardTouch.h"

#include "ServiceBroker.h"
#include "guilib/GUIMessage.h"
#include "messaging/ApplicationMessenger.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#if defined(TARGET_DARWIN_EMBEDDED)
#include "platform/darwin/ios-common/DarwinEmbedKeyboard.h"
#elif defined(TARGET_ANDROID)
#include "platform/android/activity/AndroidKeyboard.h"
#elif defined(TARGET_WASM)
#include "windowing/wasm/WasmKeyboard.h"
#elif defined(TARGET_WEBOS)
#include "windowing/wayland/WebOSKeyboard.h"
#endif

CGUIDialogKeyboardTouch::CGUIDialogKeyboardTouch()
: CGUIDialog(WINDOW_DIALOG_KEYBOARD_TOUCH, "")
, CGUIKeyboard()
, CThread("keyboard")
, m_pCharCallback(NULL)
{
}

CGUIDialogKeyboardTouch::~CGUIDialogKeyboardTouch()
{
  // the thread uses members that are gone by the time ~CThread stops it
  Cancel();
  StopThread(true);
}

bool CGUIDialogKeyboardTouch::OnMessage(CGUIMessage& message)
{
  // our thread closes the dialog once it has left the native keyboard
  if (message.GetMessage() == GUI_MSG_WINDOW_DEINIT && m_inputPending)
  {
    Cancel();
    return true;
  }

  return CGUIDialog::OnMessage(message);
}

bool CGUIDialogKeyboardTouch::ShowAndGetInput(char_callback_t pCallback, const std::string &initialString, std::string &typedString, const std::string &heading, bool bHiddenInput)
{
  // the keyboard of the last input is still up
  if (IsDialogRunning())
    return false;

#if defined(TARGET_DARWIN_EMBEDDED)
  m_keyboard.reset(new CDarwinEmbedKeyboard());
#elif defined(TARGET_ANDROID)
  m_keyboard.reset(new CAndroidKeyboard(*this));
#elif defined(TARGET_WASM)
  m_keyboard = std::make_unique<KODI::WINDOWING::WASM::CWasmKeyboard>();
#elif defined(TARGET_WEBOS)
  m_keyboard = std::make_unique<KODI::WINDOWING::WAYLAND::CWebOSKeyboard>(*this);
#endif

  if (!m_keyboard)
    return false;

  m_pCharCallback = pCallback;
  m_initialString = initialString;
  m_typedString = typedString;
  m_heading = heading;
  m_bHiddenInput = bHiddenInput;

  m_confirmed = false;
  Initialize();
  Open();

  // the render loop ended first, as Kodi goes to the background or exits. Our thread still closes
  // the dialog.
  if (m_inputPending)
  {
    Cancel();
    return false;
  }

  if (m_confirmed)
  {
    typedString = m_typedString;
    return true;
  }

  return false;
}

bool CGUIDialogKeyboardTouch::SetTextToKeyboard(const std::string &text, bool closeKeyboard)
{
  if (m_keyboard)
    return m_keyboard->SetTextToKeyboard(text, closeKeyboard);

  return false;
}

void CGUIDialogKeyboardTouch::Cancel()
{
  if (m_keyboard)
    m_keyboard->Cancel();
}

int CGUIDialogKeyboardTouch::GetWindowId() const
{
  return GetID();
}

void CGUIDialogKeyboardTouch::OnInitWindow()
{
  CGUIDialog::OnInitWindow();
  m_windowLoaded = true;

  // the last thread closed the dialog before it ended
  StopThread(true);
  m_inputPending = true;
  Create();
}

void CGUIDialogKeyboardTouch::Process()
{
  if (m_keyboard)
  {
    m_confirmed = m_keyboard->ShowAndGetInput(m_pCharCallback, m_initialString, m_typedString, m_heading, m_bHiddenInput);
  }
  m_inputPending = false;

  // like Close(), but StopThread() ends the wait
  CServiceBroker::GetAppMessenger()->SendMsgAbortable(
      TMSG_GUI_WINDOW_CLOSE, 0, 0, static_cast<CGUIWindow*>(this), GetStopEvent());
}

void CGUIDialogKeyboardTouch::DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  // the keyboard renders outside of our render region, which stays empty without controls. Check
  // it before the base class skips windows that are not dirty.
  const bool closed = !m_active && m_wasRunning;
  if (closed || (m_active && m_keyboard && m_keyboard->ConsumeRenderDirty()))
  {
    const auto& context = CServiceBroker::GetWinSystem()->GetGfxContext();
    dirtyregions.emplace_back(CRect(0, 0, context.GetWidth(), context.GetHeight()));
  }
  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogKeyboardTouch::Render()
{
  CGUIDialog::Render();
  if (m_keyboard)
    m_keyboard->Render();
}
