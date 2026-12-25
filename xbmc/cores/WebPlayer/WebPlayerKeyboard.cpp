/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPlayerKeyboard.h"

#include "GUIDialogWebKeyboard.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "utils/log.h"
#include "web/WebTextFocus.h"
#include "web/WebViewManager.h"

#include <algorithm>
#include <mutex>
#include <utility>

using namespace KODI::WEB;

namespace
{
CGUIDialogWebKeyboard* Dialog()
{
  return CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogWebKeyboard>(
      WINDOW_DIALOG_WEB_KEYBOARD);
}

// A job thread shows the dialog, so that neither the thread of the key nor Kodi's GUI thread waits
// for it.
class CWebKeyboardJob : public CJob
{
public:
  CWebKeyboardJob(std::shared_ptr<CWebPlayerKeyboard> keyboard,
                  std::string text,
                  bool hidden,
                  WebEnterKey enterKey)
    : m_keyboard(std::move(keyboard)),
      m_text(std::move(text)),
      m_hidden(hidden),
      m_enterKey(enterKey)
  {
  }

  bool DoWork() override
  {
    CGUIDialogWebKeyboard* dialog = Dialog();
    if (!dialog || !dialog->Initialize())
    {
      m_keyboard->Closed(false);
      return true;
    }

    const std::shared_ptr<CWebPlayerKeyboard> keyboard = m_keyboard;
    keyboard->Covering(dialog->GetCoveredTop());
    dialog->ShowAndEdit(
        m_text, m_hidden, m_enterKey, [keyboard](const std::string& text)
        { keyboard->Typed(text); }, [keyboard](bool confirmed) { keyboard->Closed(confirmed); });
    return true;
  }

  const char* GetType() const override { return "webkeyboard"; }

private:
  const std::shared_ptr<CWebPlayerKeyboard> m_keyboard;
  const std::string m_text;
  const bool m_hidden;
  const WebEnterKey m_enterKey;
};
} // unnamed namespace

CWebPlayerKeyboard::CWebPlayerKeyboard(std::shared_ptr<CWebViewManager> manager)
  : m_manager(std::move(manager))
{
}

bool CWebPlayerKeyboard::Open(WebViewId view, const WebTextField& field, const CRect& page)
{
  if (!field.editable)
    return false;

  std::unique_lock lock(m_section);
  if (m_ended)
    return false;
  if (m_open)
    return true;

  m_open = true;
  m_view = view;
  m_text = field.hidden ? std::string() : field.text;
  m_enterKey = field.enterKey;
  m_page = page;
  const std::string text = m_text;
  const WebEnterKey enterKey = m_enterKey;
  lock.unlock();

  CLog::Log(LOGDEBUG, "CWebPlayer: Kodi's keyboard opens on a text field of view {}", view);
  ShowDialog(text, field.hidden, enterKey);
  return true;
}

void CWebPlayerKeyboard::Close()
{
  if (IsOpen())
    CloseDialog();
}

void CWebPlayerKeyboard::End()
{
  {
    std::unique_lock lock(m_section);
    m_ended = true;
  }
  Close();
}

bool CWebPlayerKeyboard::IsOpen() const
{
  std::unique_lock lock(m_section);
  return m_open;
}

void CWebPlayerKeyboard::Covering(float coveredTop)
{
  float covered = 1.0f;
  std::unique_lock lock(m_section);
  if (m_ended)
    return;
  if (m_page.Height() > 0.0f)
    covered = std::clamp((coveredTop - m_page.y1) / m_page.Height(), 0.0f, 1.0f);
  const WebViewId view = m_view;
  lock.unlock();
  m_manager->KeepTextFieldAbove(view, covered);
}

void CWebPlayerKeyboard::Typed(const std::string& text)
{
  std::unique_lock lock(m_section);
  if (m_ended || !m_open || text == m_text)
    return;
  m_text = text;
  const WebViewId view = m_view;
  lock.unlock();
  m_manager->EnterText(view, text);
}

void CWebPlayerKeyboard::Closed(bool confirmed)
{
  std::unique_lock lock(m_section);
  m_open = false;
  const WebViewId view = m_view;
  const WebEnterKey enterKey = m_enterKey;
  const bool ended = m_ended;
  lock.unlock();
  m_manager->KeepTextFieldAbove(view, 1.0f);

  if (!confirmed || ended)
    return;

  switch (enterKey)
  {
    case WebEnterKey::GO:
    case WebEnterKey::SEARCH:
    case WebEnterKey::SEND:
      m_manager->SendKey(view, WebRemoteKey::ENTER, true);
      m_manager->SendKey(view, WebRemoteKey::ENTER, false);
      break;
    case WebEnterKey::NEXT:
      m_manager->RunScript(view, TextFieldStepScript(true));
      break;
    case WebEnterKey::PREVIOUS:
      m_manager->RunScript(view, TextFieldStepScript(false));
      break;
    case WebEnterKey::ENTER:
    case WebEnterKey::DONE:
      break;
  }
}

void CWebPlayerKeyboard::ShowDialog(const std::string& text, bool hidden, WebEnterKey enterKey)
{
  CServiceBroker::GetJobManager()->AddJob(
      new CWebKeyboardJob(shared_from_this(), text, hidden, enterKey), nullptr);
}

void CWebPlayerKeyboard::CloseDialog()
{
  if (CGUIDialogWebKeyboard* dialog = Dialog())
    dialog->Close(false, 0, true, false);
}
