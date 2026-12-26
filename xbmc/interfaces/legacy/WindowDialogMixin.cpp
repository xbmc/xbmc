/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WindowDialogMixin.h"

#include "LanguageHook.h"
#include "ServiceBroker.h"
#include "WindowInterceptor.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"

namespace XBMCAddon
{
  namespace xbmcgui
  {
    void WindowDialogMixin::show()
    {
      XBMC_TRACE;
      ++m_showCount;
      SendAction(HACK_CUSTOM_ACTION_OPENING);
    }

    void WindowDialogMixin::close()
    {
      XBMC_TRACE;
      const unsigned int showCount = m_showCount;
      SendAction(HACK_CUSTOM_ACTION_CLOSING);

      // Don't end a doModal() that another thread has started in the meantime
      if (m_showCount == showCount)
      {
        w->bModal = false;
        w->PulseActionEvent();
      }
      w->iOldWindowId = 0;
    }

    void WindowDialogMixin::SendAction(int actionId)
    {
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_PYTHON_DIALOG, actionId, 0,
                                                 static_cast<void*>(w->window->get()));

      // Processed after the action, as both messages use the same queue. If an onload or onunload
      // action opens another dialog, that dialog's message loop already processes it, so show() and
      // close() don't wait until the other dialog is closed.
      static KODI::MESSAGING::ThreadMessageCallback noop{[](void*) {}, nullptr};
      DelayedCallGuard dcguard(w->GetLanguageHook());
      CServiceBroker::GetAppMessenger()->SendMsg(TMSG_CALLBACK, -1, -1, &noop);
    }

    bool WindowDialogMixin::IsDialogRunning() const { XBMC_TRACE; return w->window->isActive(); }

    bool WindowDialogMixin::OnAction(const CAction &action)
    {
      XBMC_TRACE;
      switch (action.GetID())
      {
      case HACK_CUSTOM_ACTION_OPENING:
        {
          // This is from the CGUIPythonWindowXMLDialog::Show_Internal
          CServiceBroker::GetGUI()->GetWindowManager().RegisterDialog(w->window->get());
          // active this dialog...
          CGUIMessage msg(GUI_MSG_WINDOW_INIT,0,0);
          w->OnMessage(msg);
          w->window->setActive(true);
          //! @todo Figure out how to clean up the CAction
          return true;
        }
        break;

      case HACK_CUSTOM_ACTION_CLOSING:
        {
          // This is from the CGUIPythonWindowXMLDialog::Show_Internal
          w->window->get()->Close();
          return true;
        }
        break;
      }

      return false;
    }
  }
}



