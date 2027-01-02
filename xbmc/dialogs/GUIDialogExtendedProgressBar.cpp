/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogExtendedProgressBar.h"

#include "ServiceBroker.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIProgressControl.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/TimeUtils.h"

#include <algorithm>
#include <cmath>
#include <mutex>

#define CONTROL_LABELHEADER       30
#define CONTROL_LABELTITLE        31
#define CONTROL_PROGRESS          32

#define ITEM_SWITCH_TIME_MS       2000

std::string CGUIDialogProgressBarHandle::Text(void) const
{
  std::unique_lock lock(m_critSection);
  std::string retVal(m_strText);
  return retVal;
}

void CGUIDialogProgressBarHandle::SetText(const std::string &strText)
{
  std::unique_lock lock(m_critSection);
  m_strText = strText;
}

std::string CGUIDialogProgressBarHandle::Title(void) const
{
  std::unique_lock lock(m_critSection);
  return m_strTitle;
}

void CGUIDialogProgressBarHandle::SetTitle(const std::string &strTitle)
{
  std::unique_lock lock(m_critSection);
  m_strTitle = strTitle;
}

void CGUIDialogProgressBarHandle::SetProgress(int currentItem, int itemCount)
{
  float fPercentage = (currentItem*100.0f)/itemCount;
  if (!std::isnan(fPercentage))
    m_fPercentage = std::min(100.0f, fPercentage);
}

CGUIDialogExtendedProgressBar::CGUIDialogExtendedProgressBar(void)
  : CGUIDialog(WINDOW_DIALOG_EXT_PROGRESS, "DialogExtendedProgressBar.xml", DialogModalityType::MODELESS)
{
  SetLoadType(LOAD_ON_GUI_INIT);
  m_iLastSwitchTime = 0;
  m_iCurrentItem    = 0;
}

CGUIDialogProgressBarHandle *CGUIDialogExtendedProgressBar::GetHandle(const std::string &strTitle)
{
  auto owned{std::make_unique<CGUIDialogProgressBarHandle>(strTitle)};
  CGUIDialogProgressBarHandle* handle = owned.get();
  {
    std::unique_lock lock(m_critSection);
    m_handles.push_back(std::move(owned));
  }

  // Open asynchronously. Callers mostly run on worker threads and must not block waiting for
  // the GUI thread, which may itself be blocked joining the calling thread (e.g. when the PVR
  // EPG updater is stopped on system sleep).
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_DIALOG_OPEN, GetID());

  return handle;
}

bool CGUIDialogExtendedProgressBar::OnMessage(CGUIMessage& message)
{
  switch (message.GetMessage())
  {
  case GUI_MSG_WINDOW_INIT:
    {
      m_iLastSwitchTime = CTimeUtils::GetFrameTime();
      m_iCurrentItem = 0;
      CGUIDialog::OnMessage(message);

      UpdateState(0);
      return true;
    }
    break;
  }

  return CGUIDialog::OnMessage(message);
}

void CGUIDialogExtendedProgressBar::OnWindowLoaded()
{
  CGUIDialog::OnWindowLoaded();

  // A skin reload closes the dialog; show it again for the handles still in use.
  std::unique_lock lock(m_critSection);
  const bool inUse =
      std::ranges::any_of(m_handles, [](const auto& handle) { return !handle->IsFinished(); });
  lock.unlock();

  if (inUse)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_DIALOG_OPEN, GetID());
}

void CGUIDialogExtendedProgressBar::DoProcess(unsigned int currentTime,
                                              CDirtyRegionList& dirtyregions)
{
  // ahead of the dirty check, so a finished handle is seen with smartredraw too
  if (m_active)
  {
    UpdateState(currentTime);
    MarkDirtyRegion(DIRTY_STATE_CHILD);
  }

  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogExtendedProgressBar::UpdateState(unsigned int currentTime)
{
  std::string strHeader;
  std::string strTitle;
  float  fProgress(-1.0f);

  {
    std::unique_lock lock(m_critSection);

    std::erase_if(m_handles, [](const auto& handle) { return handle->IsFinished(); });

    if (m_handles.empty())
    {
      Close(false, 0, true, false);
      return;
    }

    // ensure the current item is in our range
    if (m_iCurrentItem >= m_handles.size())
      m_iCurrentItem = m_handles.size() - 1;

    // update the current item ptr
    if (currentTime > m_iLastSwitchTime &&
        currentTime - m_iLastSwitchTime >= ITEM_SWITCH_TIME_MS)
    {
      m_iLastSwitchTime = currentTime;

      // select next item
      if (++m_iCurrentItem > m_handles.size() - 1)
        m_iCurrentItem = 0;
    }

    CGUIDialogProgressBarHandle* handle = m_handles.at(m_iCurrentItem).get();
    if (handle)
    {
      strTitle  = handle->Text();
      strHeader = handle->Title();
      fProgress = handle->Percentage();
    }
  }

  SET_CONTROL_LABEL(CONTROL_LABELHEADER, strHeader);
  SET_CONTROL_LABEL(CONTROL_LABELTITLE, strTitle);

  if (fProgress > -1.0f)
  {
    SET_CONTROL_VISIBLE(CONTROL_PROGRESS);
    CONTROL_SELECT_ITEM(CONTROL_PROGRESS, (unsigned int)fProgress);
  }
}
