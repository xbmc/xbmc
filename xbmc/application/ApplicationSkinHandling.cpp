/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationSkinHandling.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUILargeTextureManager.h"
#include "GUIUserMessages.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "URL.h"
#include "addons/AddonManager.h"
#include "addons/AddonVersion.h"
#include "addons/Skin.h"
#include "addons/addoninfo/AddonType.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationSettingsHandling.h"
#include "application/ApplicationStackHelper.h"
#include "dialogs/GUIDialogButtonMenu.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSubMenu.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIFontManager.h"
#include "guilib/GUITextureCallbackManager.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoscopicsManager.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "playlists/PlayList.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/SkinSettings.h"
#include "settings/lib/Setting.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/log.h"
#include "video/dialogs/GUIDialogFullScreenInfo.h"
#include "windowing/WinSystem.h"

#include <set>

using namespace KODI::MESSAGING;

namespace
{
bool AllowPlaybackGap(int windowID, bool reloading)
{
  using enum KODI::PLAYLIST::Id;
  if (windowID != WINDOW_FULLSCREEN_VIDEO && windowID != WINDOW_VISUALISATION)
    return false;
  if (windowID == WINDOW_FULLSCREEN_VIDEO && g_application.IsOpeningStackPart())
    return true;

  const auto& playlist = CServiceBroker::GetPlaylistPlayer();
  auto playlistId = reloading ? playlist.GetCurrentPlaylist() : playlist.GetOpeningPlaylist();
  if (playlistId == TYPE_NONE && (!reloading || windowID == WINDOW_FULLSCREEN_VIDEO))
  {
    if (!CServiceBroker::GetGUI()->GetWindowManager().HasPendingPlaybackEnd())
      return false;

    // The end handler continues a multi-part movie before trying the next playlist item.
    const auto stack = CServiceBroker::GetAppComponents().GetComponent<CApplicationStackHelper>();
    if (stack->IsPlayingStack() && stack->HasNextStackPartFileItem() &&
        stack->IsCurrentPartFinished())
      return windowID == WINDOW_FULLSCREEN_VIDEO;

    playlistId = playlist.GetCurrentPlaylist();
    const int next = playlist.GetNextItemIdx(1);
    const auto& items = playlist.GetPlaylist(playlistId);
    if (next < 0 || next >= items.size() || items.GetPlayable() <= 0)
      return false;
  }

  if (windowID == WINDOW_FULLSCREEN_VIDEO)
    return playlistId == TYPE_VIDEO && playlist.HasPlayedFirstFile();
  return reloading || playlistId == TYPE_MUSIC;
}
} // namespace

CApplicationSkinHandling::CApplicationSkinHandling(IMsgTargetCallback* msgCb,
                                                   IWindowManagerCallback* wCb,
                                                   bool& bInitializing)
  : m_msgCb(msgCb), m_wCb(wCb), m_bInitializing(bInitializing)
{
}

bool CApplicationSkinHandling::LoadSkin(const std::string& skinID)
{
  std::shared_ptr<ADDON::CSkinInfo> skin;
  {
    ADDON::AddonPtr addon;
    if (!CServiceBroker::GetAddonMgr().GetAddon(skinID, addon, ADDON::AddonType::SKIN,
                                                ADDON::OnlyEnabled::CHOICE_YES))
    {
      CServiceBroker::GetGUI()->GetWindowManager().OnSkinLoadFailed();
      return false;
    }
    skin = std::static_pointer_cast<ADDON::CSkinInfo>(addon);
  }

  // store player and rendering state
  bool bPreviousPlayingState = false;

  enum class RENDERING_STATE
  {
    NONE,
    VIDEO,
    GAME,
  } previousRenderingState = RENDERING_STATE::NONE;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer && appPlayer->IsPlayingVideo())
  {
    bPreviousPlayingState = !appPlayer->IsPausedPlayback();
    if (bPreviousPlayingState)
      appPlayer->Pause();
    appPlayer->FlushRenderer();
    auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    const int activeWindow = windowManager.GetActiveWindow();
    // Opening Home would discard Login and the windows above it from history.
    if ((activeWindow == WINDOW_FULLSCREEN_VIDEO || activeWindow == WINDOW_FULLSCREEN_GAME) &&
        !windowManager.HasWindowInHistory(WINDOW_LOGIN_SCREEN))
    {
      windowManager.ActivateWindow(WINDOW_HOME);
      previousRenderingState =
          activeWindow == WINDOW_FULLSCREEN_VIDEO ? RENDERING_STATE::VIDEO : RENDERING_STATE::GAME;
    }
  }

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  // store current active window with its focused control
  int currentWindowID = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
  int currentFocusedControlID = -1;
  if (currentWindowID != WINDOW_INVALID)
  {
    CGUIWindow* pWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(currentWindowID);
    if (pWindow)
      currentFocusedControlID = pWindow->GetFocusedControlID();
  }

  const bool reloading = CServiceBroker::GetGUI()->GetSkinInfo() != nullptr;
  UnloadSkin();

  if (currentWindowID == WINDOW_SCREENSAVER)
  {
    // the screensaver may have just been woken up as part of UnloadSkin(), which navigates back
    // to whatever window was active before the screensaver kicked in; restore that window
    // instead of blindly reactivating the (now defunct) screensaver window
    currentWindowID = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
    currentFocusedControlID = -1;
  }

  skin->Start();

  // migrate any skin-specific settings that are still stored in guisettings.xml
  CSkinSettings::GetInstance().MigrateSettings(skin);

  // check if the skin has been properly loaded and if it has a Home.xml
  if (!skin->HasSkinFile("Home.xml"))
  {
    CLog::Log(LOGERROR, "failed to load requested skin '{}'", skin->ID());
    CServiceBroker::GetGUI()->GetWindowManager().OnSkinLoadFailed();
    return false;
  }

  CLog::Log(LOGINFO, "  load skin from: {} (version: {})", skin->Path(),
            skin->Version().asString());
  CServiceBroker::GetGUI()->SetSkinInfo(skin);

  CLog::Log(LOGINFO, "  load fonts for skin...");
  CServiceBroker::GetWinSystem()->GetGfxContext().SetMediaDir(skin->Path());
  g_directoryCache.ClearSubPaths(CURL(skin->Path()));

  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CServiceBroker::GetGUI()->GetColorManager().Load(
      settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKINCOLORS));

  skin->LoadIncludes();

  g_fontManager.LoadFonts(settings->GetString(CSettings::SETTING_LOOKANDFEEL_FONT));

  // load the skin strings in
  //! @todo Move skin language files to resources/language/ to match other addon structure
  const std::string langPath = URIUtils::AddFileToFolder(skin->Path(), "language/");
  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().LoadAddonStrings(
      langPath, settings->GetString(CSettings::SETTING_LOCALE_LANGUAGE), skin->ID());
  skin->LoadTimers();

  const auto start = std::chrono::steady_clock::now();

  CLog::Log(LOGINFO, "  load new skin...");

  // Load custom windows
  LoadCustomWindows();

  const auto end = std::chrono::steady_clock::now();
  std::chrono::duration<double, std::milli> duration = end - start;

  CLog::Log(LOGDEBUG, "Load Skin XML: {:.2f} ms", duration.count());

  CLog::Log(LOGINFO, "  initialize new skin...");
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(m_msgCb);
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(&CServiceBroker::GetPlaylistPlayer());
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(&g_fontManager);
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(
      &CServiceBroker::GetGUI()->GetTextureCallbackManager());
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(
      &CServiceBroker::GetGUI()->GetStereoscopicsManager());
  CServiceBroker::GetGUI()->GetWindowManager().SetCallback(*m_wCb);

  //@todo should be done by GUIComponents
  CServiceBroker::GetGUI()->GetWindowManager().Initialize();
  CServiceBroker::GetGUI()->GetAudioManager().Enable(true);
  CServiceBroker::GetGUI()->GetAudioManager().Load();
  CServiceBroker::GetTextureCache()->Initialize();

  if (skin->HasSkinFile("DialogFullScreenInfo.xml"))
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CGUIDialogFullScreenInfo);

  CLog::Log(LOGINFO, "  skin loaded...");

  // leave the graphics lock
  lock.unlock();

  // restore active window
  if (!m_bInitializing && currentWindowID != WINDOW_INVALID)
  {
    auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    const int target = windowManager.PrepareSkinReloadWindow(
        currentWindowID, AllowPlaybackGap(currentWindowID, reloading));
    if (target != currentWindowID)
    {
      CLog::Log(LOGWARNING, "Cannot restore window {} after skin load; activating {}",
                currentWindowID, target);
      currentWindowID = target;
      currentFocusedControlID = -1;
    }
  }

  if (currentWindowID != WINDOW_INVALID)
  {
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(currentWindowID);
    if (currentFocusedControlID != -1)
    {
      CGUIWindow* pWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(currentWindowID);
      if (pWindow && pWindow->IsWindowRunning() && pWindow->HasSaveLastControl())
      {
        CGUIMessage msg(GUI_MSG_SETFOCUS, currentWindowID, currentFocusedControlID, 0);
        pWindow->OnMessage(msg);
      }
    }
  }

  // A skin update can remove the last custom window. Cancelling a code prompt
  // can also leave a window in history that never reopened.
  if (!m_bInitializing)
  {
    auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    const bool hasLogin = windowManager.HasWindowInHistory(WINDOW_LOGIN_SCREEN);
    const int activeWindow = windowManager.GetActiveWindow();
    const auto* window = windowManager.GetWindow(activeWindow);
    if (!window || (hasLogin && !window->IsWindowRunning()))
    {
      const int fallback = hasLogin ? WINDOW_LOGIN_SCREEN : WINDOW_HOME;
      CLog::Log(LOGWARNING, "Skin load left no valid active window; activating {}", fallback);
      windowManager.ActivateWindow(fallback);
    }
  }

  // restore player and rendering state
  if (appPlayer && appPlayer->IsPlayingVideo())
  {
    // The game menu can resume playback during window activation.
    if (bPreviousPlayingState && (!appPlayer->IsPlayingGame() || appPlayer->IsPaused()))
      appPlayer->Pause();

    switch (previousRenderingState)
    {
      case RENDERING_STATE::VIDEO:
        CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
        break;
      case RENDERING_STATE::GAME:
        CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_FULLSCREEN_GAME);
        break;
      default:
        break;
    }
  }

  if (m_restoreScreenSaverDialog)
  {
    m_restoreScreenSaverDialog = false;
    const auto appPower = components.GetComponent<CApplicationPowerHandling>();
    if (appPower && appPower->IsInScreenSaver())
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_SCREENSAVER);
  }

  return true;
}

void CApplicationSkinHandling::UnloadSkin()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  if (gui == nullptr)
    return;

  std::shared_ptr<ADDON::CSkinInfo> skin = gui->GetSkinInfo();
  if (skin && m_saveSkinOnUnloading)
    skin->SaveSettings();
  else if (!m_saveSkinOnUnloading)
    m_saveSkinOnUnloading = true;

  if (skin)
  {
    skin->Unload();
    CServiceBroker::GetResourcesComponent().GetLocalizeStrings().ClearAddonStrings(skin->ID());
  }

  gui->GetAudioManager().Enable(false);

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  // A skin update unloads twice. Don't repeat a cancelled unlock prompt.
  if (!m_restoreScreenSaverDialog && appPower && appPower->IsInScreenSaver())
  {
    const bool dialogWasOpen = gui->GetWindowManager().IsWindowActive(WINDOW_SCREENSAVER);
    appPower->WakeUpScreenSaverAndDPMS();
    m_restoreScreenSaverDialog = dialogWasOpen && appPower->IsInScreenSaver();
  }

  gui->GetWindowManager().DeInitialize();

  const std::shared_ptr<CTextureCache> textureCache{CServiceBroker::GetTextureCache()};
  if (textureCache)
    textureCache->Deinitialize();

  // remove the skin-dependent window
  gui->GetWindowManager().Delete(WINDOW_DIALOG_FULLSCREEN_INFO);

  gui->GetTextureManager().Cleanup();
  gui->GetLargeTextureManager().CleanupUnusedImages(true);

  g_fontManager.Clear();

  gui->GetColorManager().Clear();

  gui->GetInfoManager().Clear();

  gui->UnloadSkin();
  CLog::Log(LOGINFO, "Unloaded skin");
}

bool CApplicationSkinHandling::LoadCustomWindows()
{
  // Start from wherever home.xml is
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (!skin)
    return false;

  std::vector<std::string> vecSkinPath;
  skin->GetSkinPaths(vecSkinPath);

  // A skin can have more than one <res> folder (e.g. a resolution/aspect-matched folder
  // plus a default fallback folder). The same custom*.xml is commonly present, unchanged,
  // in more than one of these folders, so track which files have already been processed
  // to tell an expected duplicate from a genuine window id collision.
  std::set<std::string> processedSkinFiles;

  for (const auto& skinPath : vecSkinPath)
  {
    CLog::Log(LOGINFO, "Loading custom window XMLs from skin path {}", skinPath);

    CFileItemList items;
    if (XFILE::CDirectory::GetDirectory(skinPath, items, ".xml", XFILE::DIR_FLAG_NO_FILE_DIRS))
    {
      for (const auto& item : items)
      {
        if (item->IsFolder())
          continue;

        std::string skinFile = URIUtils::GetFileName(item->GetPath());
        if (StringUtils::StartsWithNoCase(skinFile, "custom"))
        {
          std::string skinFileLower = skinFile;
          StringUtils::ToLower(skinFileLower);

          CXBMCTinyXML2 xmlDoc;
          if (!xmlDoc.LoadFile(item->GetPath()))
          {
            CLog::Log(LOGERROR, "Unable to load custom window XML {}. Line {}\n{}", item->GetPath(),
                      xmlDoc.ErrorLineNum(), xmlDoc.ErrorStr());
            continue;
          }

          // Root element should be <window>
          const tinyxml2::XMLElement* pRootElement = xmlDoc.RootElement();
          std::string strValue = pRootElement->Value();
          if (!StringUtils::EqualsNoCase(strValue, "window"))
          {
            CLog::Log(LOGERROR, "No <window> root element found for custom window in {}", skinFile);
            continue;
          }

          int id = WINDOW_INVALID;

          // Read the type attribute or element to get the window type to create
          // If no type is specified, create a CGUIWindow as default
          std::string strType;
          if (pRootElement->Attribute("type"))
            strType = pRootElement->Attribute("type");
          else
          {
            const tinyxml2::XMLNode* pType = pRootElement->FirstChildElement("type");
            if (pType && pType->FirstChild())
              strType = pType->FirstChild()->Value();
          }

          // Read the id attribute or element to get the window id
          if (pRootElement->Attribute("id"))
            pRootElement->QueryIntAttribute("id", &id);
          else
          {
            const tinyxml2::XMLNode* pType = pRootElement->FirstChildElement("id");
            if (pType && pType->FirstChild())
              id = atol(pType->FirstChild()->Value());
          }

          int windowId = id + WINDOW_HOME;
          if (id == WINDOW_INVALID ||
              CServiceBroker::GetGUI()->GetWindowManager().GetWindow(windowId))
          {
            // A skin file of the same name was already successfully loaded from a
            // higher-priority skin path (e.g. the resolution-matched <res> folder). This is
            // the expected fallback duplicate from a lower-priority <res> folder, not a
            // genuine id collision, so skip it quietly.
            if (id != WINDOW_INVALID &&
                processedSkinFiles.find(skinFileLower) != processedSkinFiles.end())
            {
              CLog::Log(LOGDEBUG,
                        "Skipping duplicate custom window {} already loaded from a "
                        "higher-priority skin path",
                        skinFile);
              continue;
            }

            // No id specified or id already in use
            CLog::Log(LOGERROR, "No id specified or id already in use for custom window in {}",
                      skinFile);
            continue;
          }

          CGUIWindow* pWindow = nullptr;
          bool hasVisibleCondition = false;

          if (StringUtils::EqualsNoCase(strType, "dialog"))
          {
            DialogModalityType modality = DialogModalityType::MODAL;
            hasVisibleCondition = pRootElement->FirstChildElement("visible") != nullptr;
            // By default dialogs that have visible conditions are considered modeless unless explicitly
            // set to "modal" by the skinner using the "modality" attribute in the root XML element of the window
            if (hasVisibleCondition &&
                (!pRootElement->Attribute("modality") ||
                 !StringUtils::EqualsNoCase(pRootElement->Attribute("modality"), "modal")))
              modality = DialogModalityType::MODELESS;

            pWindow = new CGUIDialog(windowId, skinFile, modality);
          }
          else if (StringUtils::EqualsNoCase(strType, "submenu"))
          {
            pWindow = new CGUIDialogSubMenu(windowId, skinFile);
          }
          else if (StringUtils::EqualsNoCase(strType, "buttonmenu"))
          {
            pWindow = new CGUIDialogButtonMenu(windowId, skinFile);
          }
          else
          {
            pWindow = new CGUIWindow(windowId, skinFile);
          }

          if (!pWindow)
          {
            CLog::Log(LOGERROR, "Failed to create custom window from {}", skinFile);
            continue;
          }

          pWindow->SetCustom(true);

          // Determining whether our custom dialog is modeless (visible condition is present)
          // will be done on load. Therefore we need to initialize the custom dialog on gui init.
          pWindow->SetLoadType(hasVisibleCondition ? CGUIWindow::LOAD_ON_GUI_INIT
                                                   : CGUIWindow::KEEP_IN_MEMORY);

          CServiceBroker::GetGUI()->GetWindowManager().AddCustomWindow(pWindow);
          processedSkinFiles.insert(skinFileLower);
        }
      }
    }
  }
  return true;
}

void CApplicationSkinHandling::ReloadSkin(bool confirm)
{
  auto gui = CServiceBroker::GetGUI();
  if (gui == nullptr)
    return;

  auto skin = gui->GetSkinInfo();
  if (!skin || m_bInitializing)
    return; // Don't allow reload before skin is loaded by system

  // Reloading destroys every control in every window, and the GUI message handlers
  // suspended below a nested render loop still hold pointers into that tree. Wait for
  // the stack to unwind.
  if (gui->GetWindowManager().IsNested())
  {
    m_pendingSkinReload = true;
    m_pendingSkinReloadConfirm = m_pendingSkinReloadConfirm || confirm;
    return;
  }

  std::string oldSkin = skin->ID();

  CApplicationSettingsHandling::ApplyRasterSettings();

  CGUIMessage msg(GUI_MSG_LOAD_SKIN, -1, gui->GetWindowManager().GetActiveWindow());
  gui->GetWindowManager().SendMessage(msg);

  // Let listeners (e.g. addons with their own custom windows) know the skin is about
  // to be unloaded before the window manager tears their windows down, since the C++
  // OnDeinitWindow path gives the script engine no way to react in time.
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::GUIEvent{ANNOUNCEMENT::EVENT::GUI::SkinUnloading{}});

  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  std::string newSkin = settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN);
  if (LoadSkin(newSkin))
  {
    // The new skin is up with a valid active window, so listeners can safely rebuild
    // any windows they had open.
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::GUIEvent{ANNOUNCEMENT::EVENT::GUI::SkinLoaded{}});

    /* The Reset() or SetString() below will cause recursion, so the m_confirmSkinChange boolean is set so as to not prompt the
       user as to whether they want to keep the current skin. */
    if (confirm && m_confirmSkinChange)
    {
      if (HELPERS::ShowYesNoDialogText(CVariant{13123}, CVariant{13111}, CVariant{""}, CVariant{""},
                                       10000) != HELPERS::DialogResponse::CHOICE_YES)
      {
        m_confirmSkinChange = false;
        settings->SetString(CSettings::SETTING_LOOKANDFEEL_SKIN, oldSkin);
      }
      else if (!gui->GetWindowManager().HasWindowInHistory(WINDOW_LOGIN_SCREEN))
        gui->GetWindowManager().ActivateWindow(WINDOW_STARTUP_ANIM);
    }
  }
  else
  {
    // Tell listeners the reload has failed so anyone that reacted to OnSkinUnloading
    // doesn't wait forever. The fallback to the default skin below reloads again and
    // announces its own events.
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::GUIEvent{ANNOUNCEMENT::EVENT::GUI::SkinLoadFailed{}});

    // skin failed to load - we revert to the default only if we didn't fail loading the default
    auto setting = settings->GetSetting(CSettings::SETTING_LOOKANDFEEL_SKIN);
    if (!setting)
    {
      CLog::Log(LOGFATAL, "Failed to load setting for: {}", CSettings::SETTING_LOOKANDFEEL_SKIN);
      return;
    }

    std::string defaultSkin = std::static_pointer_cast<CSettingString>(setting)->GetDefault();
    if (newSkin != defaultSkin)
    {
      m_confirmSkinChange = false;
      setting->Reset();
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Error,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24102),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24103));
    }
  }
  m_confirmSkinChange = true;
}

void CApplicationSkinHandling::ProcessPendingSkinReload()
{
  if (!m_pendingSkinReload)
    return;

  const auto gui = CServiceBroker::GetGUI();
  if (gui == nullptr || gui->GetWindowManager().IsNested())
    return;

  const bool confirm = m_pendingSkinReloadConfirm;
  m_pendingSkinReload = false;
  m_pendingSkinReloadConfirm = false;
  ReloadSkin(confirm);
}

void CApplicationSkinHandling::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  const std::string& settingId = setting->GetId();

  if (settingId == CSettings::SETTING_LOOKANDFEEL_SKIN ||
      settingId == CSettings::SETTING_LOOKANDFEEL_FONT ||
      settingId == CSettings::SETTING_LOOKANDFEEL_SKINTHEME ||
      settingId == CSettings::SETTING_LOOKANDFEEL_SKINCOLORS)
  {
    // check if we should ignore this change event due to changing skins in which case we have to
    // change several settings and each one of them could lead to a complete skin reload which would
    // result in multiple skin reloads. Therefore we manually specify to ignore specific settings
    // which are going to be changed.
    if (m_ignoreSkinSettingChanges)
      return;

    // if the skin changes and the current color/theme/font is not the default one, reset
    // the it to the default value
    if (settingId == CSettings::SETTING_LOOKANDFEEL_SKIN)
    {
      const std::shared_ptr<CSettings> settings =
          CServiceBroker::GetSettingsComponent()->GetSettings();
      SettingPtr skinRelatedSetting =
          settings->GetSetting(CSettings::SETTING_LOOKANDFEEL_SKINCOLORS);
      if (!skinRelatedSetting->IsDefault())
      {
        m_ignoreSkinSettingChanges = true;
        skinRelatedSetting->Reset();
      }

      skinRelatedSetting = settings->GetSetting(CSettings::SETTING_LOOKANDFEEL_SKINTHEME);
      if (!skinRelatedSetting->IsDefault())
      {
        m_ignoreSkinSettingChanges = true;
        skinRelatedSetting->Reset();
      }

      skinRelatedSetting = settings->GetSetting(CSettings::SETTING_LOOKANDFEEL_FONT);
      if (!skinRelatedSetting->IsDefault())
      {
        m_ignoreSkinSettingChanges = true;
        skinRelatedSetting->Reset();
      }
    }
    else if (settingId == CSettings::SETTING_LOOKANDFEEL_SKINTHEME)
    {
      std::shared_ptr<CSettingString> skinColorsSetting = std::static_pointer_cast<CSettingString>(
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
              CSettings::SETTING_LOOKANDFEEL_SKINCOLORS));
      std::shared_ptr<CSettingString> skinFontSetting = std::static_pointer_cast<CSettingString>(
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
              CSettings::SETTING_LOOKANDFEEL_FONT));
      m_ignoreSkinSettingChanges = true;

      // we also need to adjust the skin color theme and fontset
      std::string theme = static_cast<const CSettingString&>(*setting).GetValue();
      if (setting->IsDefault() || StringUtils::EqualsNoCase(theme, "Textures.xbt"))
      {
        skinColorsSetting->Reset();
        skinFontSetting->Reset();
      }
      else
      {
        URIUtils::RemoveExtension(theme);
        skinColorsSetting->SetValue(theme);
        skinFontSetting->SetValue(theme);
      }
    }

    m_ignoreSkinSettingChanges = false;

    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    if (skin)
    {
      // now we can finally reload skins
      std::string builtin("ReloadSkin");
      if (settingId == CSettings::SETTING_LOOKANDFEEL_SKIN && m_confirmSkinChange)
        builtin += "(confirm)";
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr, builtin);
    }
  }
  else if (settingId == CSettings::SETTING_LOOKANDFEEL_SKINZOOM)
  {
    CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_WINDOW_RESIZE);
    CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  }
}

void CApplicationSkinHandling::ProcessSkin() const
{
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (skin)
    skin->ProcessTimers();
}
