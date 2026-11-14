/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRGUIActionListener.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationActionListeners.h"
#include "application/ApplicationComponents.h"
#include "dialogs/GUIDialogNumeric.h"
#include "filesystem/AddonsPaths.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "messaging/ApplicationMessenger.h"
#include "pvr/PVRManager.h"
#include "pvr/PVRPlaybackState.h"
#include "pvr/addons/PVRClients.h"
#include "pvr/channels/PVRChannel.h"
#include "pvr/channels/PVRChannelGroup.h"
#include "pvr/channels/PVRChannelGroups.h"
#include "pvr/channels/PVRChannelGroupsContainer.h"
#include "pvr/guilib/PVRGUIActionsChannels.h"
#include "pvr/guilib/PVRGUIActionsDatabase.h"
#include "pvr/guilib/PVRGUIActionsHbbTV.h"
#include "pvr/guilib/PVRGUIActionsPlayback.h"
#include "pvr/guilib/PVRGUIActionsTimers.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"

#include <memory>
#include <string>

namespace PVR
{

CPVRGUIActionListener::CPVRGUIActionListener()
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appListener = components.GetComponent<CApplicationActionListeners>();
  appListener->RegisterActionListener(this);
  CServiceBroker::GetSettingsComponent()->GetSettings()->RegisterCallback(
      this,
      {CSettings::SETTING_PVRPARENTAL_ENABLED, CSettings::SETTING_PVRMANAGER_RESETDB,
       CSettings::SETTING_EPG_RESETEPG, CSettings::SETTING_PVRMANAGER_ADDONS,
       CSettings::SETTING_PVRMANAGER_CLIENTPRIORITIES, CSettings::SETTING_PVRMANAGER_CHANNELMANAGER,
       CSettings::SETTING_PVRMANAGER_GROUPMANAGER, CSettings::SETTING_PVRMANAGER_CHANNELSCAN,
       CSettings::SETTING_PVRMENU_SEARCHICONS, CSettings::SETTING_EPG_PAST_DAYSTODISPLAY,
       CSettings::SETTING_EPG_FUTURE_DAYSTODISPLAY,
       CSettings::SETTING_PVRPOWERMANAGEMENT_DAILYWAKEUPTIME});
}

CPVRGUIActionListener::~CPVRGUIActionListener()
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->UnregisterCallback(this);
  auto& components = CServiceBroker::GetAppComponents();
  const auto appListener = components.GetComponent<CApplicationActionListeners>();
  appListener->UnregisterActionListener(this);
}

void CPVRGUIActionListener::Init(CPVRManager& mgr)
{
  mgr.Events().Subscribe(this,
                         [](const PVREvent& event)
                         {
                           if (event == PVREvent::AnnounceReminder)
                           {
                             if (g_application.IsInitialized())
                             {
                               // if GUI is ready, dispatch to GUI thread and handle the action there
                               CServiceBroker::GetAppMessenger()->PostMsg(
                                   TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                                   static_cast<void*>(new CAction(ACTION_PVR_ANNOUNCE_REMINDERS)));
                             }
                           }
                         });
}

void CPVRGUIActionListener::Deinit(CPVRManager& mgr)
{
  mgr.Events().Unsubscribe(this);
}

ChannelSwitchMode CPVRGUIActionListener::GetChannelSwitchMode(int iAction)
{
  if ((iAction == ACTION_MOVE_UP || iAction == ACTION_MOVE_DOWN) &&
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_PVRPLAYBACK_CONFIRMCHANNELSWITCH))
    return ChannelSwitchMode::NO_SWITCH;

  return ChannelSwitchMode::INSTANT_OR_DELAYED_SWITCH;
}

bool CPVRGUIActionListener::OnAction(const CAction& action)
{
  bool bIsJumpSMS = false;
  bool bIsPlayingPVR = CServiceBroker::GetPVRManager().PlaybackState()->IsPlaying() &&
                       g_application.CurrentFileItem().HasPVRChannelInfoTag();

  switch (action.GetID())
  {
    case ACTION_TELETEXT_RED:
    case ACTION_TELETEXT_GREEN:
    case ACTION_TELETEXT_YELLOW:
    case ACTION_TELETEXT_BLUE:
    {
      // Only reached if no window or dialog consumed the action, e.g. the teletext.
      if (!CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_FULLSCREEN_VIDEO) &&
          !CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_VISUALISATION))
        return false;

      if (CServiceBroker::GetPVRManager().Get<PVR::GUI::HbbTV>().OnColourKey(action.GetID()))
        return true;

      // Without an application for the key, it keeps the action of the global keymap.
      CInputManager& inputManager = CServiceBroker::GetInputManager();
      const CAction global = inputManager.GetAction(-1, CKey(action.GetButtonCode()));
      if (global.GetID() == ACTION_NONE || global.GetID() == action.GetID())
        return false;

      inputManager.QueueAction(global);
      return true;
    }

    case ACTION_PVR_PLAY:
    case ACTION_PVR_PLAY_TV:
    case ACTION_PVR_PLAY_RADIO:
    {
      // see if we're already playing a PVR stream and if not or the stream type
      // doesn't match the demanded type, start playback of according type
      switch (action.GetID())
      {
        case ACTION_PVR_PLAY:
          if (!bIsPlayingPVR)
            CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SwitchToChannel(
                PlaybackType::TYPE_ANY);
          break;
        case ACTION_PVR_PLAY_TV:
          if (!bIsPlayingPVR || g_application.CurrentFileItem().GetPVRChannelInfoTag()->IsRadio())
            CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SwitchToChannel(
                PlaybackType::TYPE_TV);
          break;
        case ACTION_PVR_PLAY_RADIO:
          if (!bIsPlayingPVR || !g_application.CurrentFileItem().GetPVRChannelInfoTag()->IsRadio())
            CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SwitchToChannel(
                PlaybackType::TYPE_RADIO);
          break;
        default:
          break;
      }
      return true;
    }

    case ACTION_JUMP_SMS2:
    case ACTION_JUMP_SMS3:
    case ACTION_JUMP_SMS4:
    case ACTION_JUMP_SMS5:
    case ACTION_JUMP_SMS6:
    case ACTION_JUMP_SMS7:
    case ACTION_JUMP_SMS8:
    case ACTION_JUMP_SMS9:
      bIsJumpSMS = true;
      // fallthru is intended
      [[fallthrough]];
    case REMOTE_0:
    case REMOTE_1:
    case REMOTE_2:
    case REMOTE_3:
    case REMOTE_4:
    case REMOTE_5:
    case REMOTE_6:
    case REMOTE_7:
    case REMOTE_8:
    case REMOTE_9:
    case ACTION_CHANNEL_NUMBER_SEP:
    {
      if (!bIsPlayingPVR)
        return false;

      if (CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_FULLSCREEN_VIDEO) ||
          CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_VISUALISATION))
      {
        // do not consume action if a python modal is the top most dialog
        // as a python modal can't return that it consumed the action.
        if (CServiceBroker::GetGUI()->GetWindowManager().IsPythonWindow(
                CServiceBroker::GetGUI()->GetWindowManager().GetTopmostModalDialog()))
          return false;

        char cCharacter;
        if (action.GetID() == ACTION_CHANNEL_NUMBER_SEP)
        {
          cCharacter = CPVRChannelNumber::SEPARATOR;
        }
        else
        {
          int iRemote =
              bIsJumpSMS ? action.GetID() - (ACTION_JUMP_SMS2 - REMOTE_2) : action.GetID();
          cCharacter = static_cast<char>(iRemote - REMOTE_0) + '0';
        }
        CServiceBroker::GetPVRManager()
            .Get<PVR::GUI::Channels>()
            .GetChannelNumberInputHandler()
            .AppendChannelNumberCharacter(cCharacter);
        return true;
      }
      return false;
    }

    case ACTION_SHOW_INFO:
    {
      if (!bIsPlayingPVR)
        return false;

      CServiceBroker::GetPVRManager().Get<PVR::GUI::Channels>().GetChannelNavigator().ToggleInfo();
      return true;
    }

    case ACTION_SELECT_ITEM:
    {
      if (!bIsPlayingPVR)
        return false;

      // If the button that caused this action matches action "Select" ...
      if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_PVRPLAYBACK_CONFIRMCHANNELSWITCH) &&
          CServiceBroker::GetPVRManager()
              .Get<PVR::GUI::Channels>()
              .GetChannelNavigator()
              .IsPreview())
      {
        // ... and if "confirm channel switch" setting is active and a channel
        // preview is currently shown, switch to the currently previewed channel.
        CServiceBroker::GetPVRManager()
            .Get<PVR::GUI::Channels>()
            .GetChannelNavigator()
            .SwitchToCurrentChannel();
        return true;
      }
      else if (CServiceBroker::GetPVRManager()
                   .Get<PVR::GUI::Channels>()
                   .GetChannelNumberInputHandler()
                   .CheckInputAndExecuteAction())
      {
        // ... or if the action was processed by direct channel number input, we're done.
        return true;
      }
      return false;
    }

    case ACTION_NEXT_ITEM:
    {
      if (!bIsPlayingPVR)
        return false;

      CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SeekForward();
      return true;
    }

    case ACTION_PREV_ITEM:
    {
      if (!bIsPlayingPVR)
        return false;

      CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SeekBackward(
          CApplication::ACTION_PREV_ITEM_THRESHOLD);
      return true;
    }

    case ACTION_MOVE_UP:
    case ACTION_CHANNEL_UP:
    {
      if (!bIsPlayingPVR)
        return false;

      CServiceBroker::GetPVRManager()
          .Get<PVR::GUI::Channels>()
          .GetChannelNavigator()
          .SelectNextChannel(GetChannelSwitchMode(action.GetID()));
      return true;
    }

    case ACTION_MOVE_DOWN:
    case ACTION_CHANNEL_DOWN:
    {
      if (!bIsPlayingPVR)
        return false;

      CServiceBroker::GetPVRManager()
          .Get<PVR::GUI::Channels>()
          .GetChannelNavigator()
          .SelectPreviousChannel(GetChannelSwitchMode(action.GetID()));
      return true;
    }

    case ACTION_CHANNEL_SWITCH:
    {
      if (!bIsPlayingPVR)
        return false;

      const auto iChannelNumber{static_cast<int>(action.GetAmount(0))};
      const auto iSubChannelNumber{static_cast<int>(action.GetAmount(1))};

      const std::shared_ptr<const CPVRPlaybackState> playbackState =
          CServiceBroker::GetPVRManager().PlaybackState();
      const std::shared_ptr<const CPVRChannelGroup> activeGroup =
          playbackState->GetActiveChannelGroup(playbackState->IsPlayingRadio());
      const std::shared_ptr<CPVRChannelGroupMember> groupMember =
          activeGroup->GetByChannelNumber(CPVRChannelNumber(iChannelNumber, iSubChannelNumber));

      if (!groupMember)
        return false;

      CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SwitchToChannel(
          CFileItem(groupMember));
      return true;
    }

    case ACTION_RECORD:
    {
      CServiceBroker::GetPVRManager().Get<PVR::GUI::Timers>().ToggleRecordingOnPlayingChannel();
      return true;
    }

    case ACTION_PVR_ANNOUNCE_REMINDERS:
    {
      CServiceBroker::GetPVRManager().Get<PVR::GUI::Timers>().AnnounceReminders();
      return true;
    }

    default:
      break;
  }
  return false;
}

void CPVRGUIActionListener::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == nullptr)
    return;

  const std::string& settingId = setting->GetId();
  if (settingId == CSettings::SETTING_PVRPARENTAL_ENABLED)
  {
    if (std::static_pointer_cast<const CSettingBool>(setting)->GetValue() &&
        CServiceBroker::GetSettingsComponent()
            ->GetSettings()
            ->GetString(CSettings::SETTING_PVRPARENTAL_PIN)
            .empty())
    {
      std::string newPassword = "";
      // password set... save it
      if (CGUIDialogNumeric::ShowAndVerifyNewPassword(newPassword))
        CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
            CSettings::SETTING_PVRPARENTAL_PIN, newPassword);
      // password not set... disable parental
      else
        std::static_pointer_cast<CSettingBool>(std::const_pointer_cast<CSetting>(setting))
            ->SetValue(false);
    }
  }
  else if (settingId == CSettings::SETTING_EPG_PAST_DAYSTODISPLAY)
  {
    CServiceBroker::GetPVRManager().Clients()->SetEPGMaxPastDays(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
  }
  else if (settingId == CSettings::SETTING_EPG_FUTURE_DAYSTODISPLAY)
  {
    CServiceBroker::GetPVRManager().Clients()->SetEPGMaxFutureDays(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
  }
}

void CPVRGUIActionListener::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  auto& windowManager{CServiceBroker::GetGUI()->GetWindowManager()};
  auto& pvrManager{CServiceBroker::GetPVRManager()};
  if (setting == nullptr)
    return;

  const std::string& settingId = setting->GetId();
  if (settingId == CSettings::SETTING_PVRMANAGER_RESETDB)
  {
    pvrManager.Get<PVR::GUI::Database>().ResetDatabase(false);
  }
  else if (settingId == CSettings::SETTING_EPG_RESETEPG)
  {
    pvrManager.Get<PVR::GUI::Database>().ResetDatabase(true);
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_CLIENTPRIORITIES)
  {
    if (pvrManager.IsStarted())
    {
      CGUIDialog* dialog = windowManager.GetDialog(WINDOW_DIALOG_PVR_CLIENT_PRIORITIES);
      if (dialog)
      {
        dialog->Open();
        pvrManager.ChannelGroups()->UpdateFromClients({});
      }
    }
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_CHANNELMANAGER)
  {
    if (pvrManager.IsStarted())
    {
      CGUIDialog* dialog = windowManager.GetDialog(WINDOW_DIALOG_PVR_CHANNEL_MANAGER);
      if (dialog)
        dialog->Open();
    }
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_GROUPMANAGER)
  {
    if (pvrManager.IsStarted())
    {
      CGUIDialog* dialog = windowManager.GetDialog(WINDOW_DIALOG_PVR_GROUP_MANAGER);
      if (dialog)
        dialog->Open();
    }
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_CHANNELSCAN)
  {
    pvrManager.Get<PVR::GUI::Channels>().StartChannelScan();
  }
  else if (settingId == CSettings::SETTING_PVRMENU_SEARCHICONS)
  {
    pvrManager.TriggerSearchMissingChannelIcons();
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_ADDONS)
  {
    const std::vector<std::string> params{
        std::string{KODI::ADDONS::DEFAULT_BINARY_ADDONS_SOURCE} + "kodi.pvrclient", "return"};
    windowManager.ActivateWindow(WINDOW_ADDON_BROWSER, params);
  }
  else if (settingId == CSettings::SETTING_PVRPOWERMANAGEMENT_DAILYWAKEUPTIME)
  {
    const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
    std::string waketime{settings->GetString(settingId)};
    if (CGUIDialogNumeric::ShowAndGetSeconds(
            waketime, CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                          19248))) // Daily wakeup time (HH:MM:SS)
    {
      settings->SetString(settingId, waketime);
    }
  }
}

} // namespace PVR
