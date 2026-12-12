/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GameUtils.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/Addon.h"
#include "addons/AddonInstaller.h"
#include "addons/AddonManager.h"
#include "addons/BinaryAddonCache.h"
#include "addons/addoninfo/AddonType.h"
#include "cores/RetroPlayer/guibridge/GUIGameRenderManager.h"
#include "cores/RetroPlayer/guibridge/GUIGameSettingsHandle.h"
#include "cores/RetroPlayer/savestates/ISavestate.h"
#include "cores/RetroPlayer/savestates/SavestateDatabase.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogOK.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/AddonsDirectory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "games/addons/GameClient.h"
#include "games/addons/cheevos/GameClientCheevos.h"
#include "games/database/GameDatabase.h"
#include "games/dialogs/GUIDialogSelectGameClient.h"
#include "games/dialogs/GUIDialogSelectSavestate.h"
#include "games/tags/GameInfoTag.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/Crc32.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <vector>

using namespace KODI;
using namespace GAME;

namespace
{
constexpr auto GAMES_FOLDER = "special://profile/games";
constexpr size_t MAX_NAME_BYTES = 200;
// The file name and the two folders above it
constexpr size_t KEY_PARTS = 3;

// The folders and file name of a location, without its protocol or server.
// A game in an archive continues the path of the archive's own location.
void AddPathParts(const CURL& url, std::vector<std::string>& parts)
{
  if (url.HasParentInHostname())
    AddPathParts(CURL(url.GetHostName()), parts);

  // A Windows drive letter or network server is where the library is, not part of it
  bool skipRoot = URIUtils::IsDOSPath(url.GetFileName());

  constexpr std::array<std::string_view, 2> separators{"/", "\\"};
  for (std::string& part : StringUtils::Split(url.GetFileName(), separators))
  {
    if (part.empty())
      continue;
    if (skipRoot)
      skipRoot = false;
    else
      parts.emplace_back(std::move(part));
  }
}
} // namespace

// Initialize static state
ADDON::VECADDONS CGameUtils::m_installableGameAddons;
bool CGameUtils::m_checkInstallable{false};
std::mutex CGameUtils::m_installableMutex;

bool CGameUtils::FillInGameClient(CFileItem& item, std::string& savestatePath)
{
  using namespace ADDON;

  if (item.GetGameInfoTag()->GetGameClient().empty())
  {
    // If the fileitem is an add-on, fall back to that
    if (item.HasAddonInfo() && item.GetAddonInfo()->Type() == AddonType::GAMEDLL)
    {
      item.GetGameInfoTag()->SetGameClient(item.GetAddonInfo()->ID());
    }
    else
    {
      if (!CGUIDialogSelectSavestate::ShowAndGetSavestate(item.GetDynPath(), savestatePath))
        return false;

      if (!savestatePath.empty())
      {
        RETRO::CSavestateDatabase db;
        std::unique_ptr<RETRO::ISavestate> save = RETRO::CSavestateDatabase::AllocateSavestate();
        db.GetSavestate(savestatePath, *save);

        //! @todo Remove this when we can load compressed savestates
        if (save->IsCompressed())
        {
          // "Error"
          // "This savestate is compressed and can't be loaded by this version of Kodi."
          CGUIDialogOK::ShowAndGetInput(257, 35298);
          return false;
        }

        item.GetGameInfoTag()->SetGameClient(save->GameClientID());
      }
      else
      {
        // No game client specified, need to ask the user
        GameClientVector candidates;
        GameClientVector installable;
        bool bHasVfsGameClient;
        GetInstalledGameClients(item, candidates, bHasVfsGameClient);

        // An emulator remembered for this game, or for a folder above it,
        // answers the question without asking
        const std::string defaultClient = GetDefaultGameClient(item.GetPath(), candidates);
        if (!defaultClient.empty())
        {
          item.GetGameInfoTag()->SetGameClient(defaultClient);
        }
        else
        {
          GetInstallableGameClients(item, installable, bHasVfsGameClient);

          if (candidates.empty() && installable.empty())
          {
            // if: "This game can only be played directly from a hard drive or partition. Compressed files must be extracted."
            // else: "This game isn't compatible with any available emulators."
            int errorTextId = bHasVfsGameClient ? 35214 : 35212;

            // "Failed to play game"
            MESSAGING::HELPERS::ShowOKDialogText(CVariant{35210}, CVariant{errorTextId});
          }
          else if (candidates.size() == 1 && installable.empty())
          {
            // Only 1 option, avoid prompting the user
            item.GetGameInfoTag()->SetGameClient(candidates[0]->ID());
          }
          else
          {
            std::string gameClient = CGUIDialogSelectGameClient::ShowAndGetGameClient(
                item.GetDynPath(), candidates, installable);

            if (!gameClient.empty())
              item.GetGameInfoTag()->SetGameClient(gameClient);
          }
        }
      }
    }
  }

  const std::string gameClient = item.GetGameInfoTag()->GetGameClient();
  if (gameClient.empty())
    return false;

  if (Install(gameClient))
  {
    // If the addon is disabled we need to enable it
    if (!Enable(gameClient))
    {
      CLog::Log(LOGDEBUG, "Failed to enable game client {}", gameClient);
      item.GetGameInfoTag()->SetGameClient("");
    }
  }
  else
  {
    CLog::Log(LOGDEBUG, "Failed to install game client: {}", gameClient);
    item.GetGameInfoTag()->SetGameClient("");
  }

  return !item.GetGameInfoTag()->GetGameClient().empty();
}

std::string CGameUtils::GetDefaultGameClient(const std::string& path,
                                             const GameClientVector& candidates)
{
  if (path.empty())
    return "";

  CGameDatabase db;
  if (!db.Open())
    return "";

  const std::string gameClient = db.GameClients().GetGameClientForGame(path);
  if (gameClient.empty())
    return "";

  // A remembered emulator is a preference, not an instruction. It is only used
  // if it can still open this game: one set on a folder has no idea what else
  // was put in that folder later, and one set before the emulator was
  // uninstalled would otherwise stop the game loading at all. Where it does not
  // fit, say so and let the user be asked, which is what would have happened
  // had nothing been remembered.
  const bool bCanOpen = std::any_of(candidates.begin(), candidates.end(),
                                    [&gameClient](const GameClientPtr& candidate)
                                    { return candidate->ID() == gameClient; });
  if (!bCanOpen)
  {
    CLog::Log(LOGDEBUG, "GAME: Ignoring remembered emulator {} for {}: it can't open this game",
              gameClient, CURL::GetRedacted(path));
    return "";
  }

  CLog::Log(LOGDEBUG, "GAME: Opening {} with remembered emulator {}", CURL::GetRedacted(path),
            gameClient);

  return gameClient;
}

bool CGameUtils::ChooseAndSetDefaultGameClient(const CFileItem& item)
{
  using namespace ADDON;

  const std::string path = item.GetPath();
  if (path.empty())
    return false;

  // A folder can be given anything later, so it offers every emulator that is
  // installed. A game only offers the ones that can open it.
  GameClientVector emulators;
  if (item.IsFolder())
  {
    VECADDONS addons;
    CServiceBroker::GetBinaryAddonCache().GetAddons(addons, AddonType::GAMEDLL);
    for (const auto& addon : addons)
      emulators.emplace_back(std::static_pointer_cast<CGameClient>(addon));
  }
  else
  {
    bool bHasVfsGameClient = false;
    GetInstalledGameClients(item, emulators, bHasVfsGameClient);
  }

  CGUIDialogSelect* dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
          WINDOW_DIALOG_SELECT);
  if (dialog == nullptr)
    return false;

  CGameDatabase db;
  if (!db.Open())
    return false;

  const std::string currentGameClient = db.GameClients().GetGameClient(path);

  dialog->Reset();
  dialog->SetHeading(CVariant{35510}); // "Default emulator"
  dialog->SetUseDetails(true);

  CFileItemList items;

  // First, so that clearing is as easy to reach as setting
  {
    CFileItemPtr noneItem = std::make_shared<CFileItem>(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(231)); // "None"
    noneItem->SetPath("");
    items.Add(std::move(noneItem));
  }

  for (const auto& emulator : emulators)
  {
    CFileItemPtr emulatorItem(XFILE::CAddonsDirectory::FileItemFromAddon(emulator, emulator->ID()));
    if (emulator->ID() == currentGameClient)
    {
      emulatorItem->SetLabel2(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35511)); // "Current"
      emulatorItem->Select(true);
    }
    items.Add(std::move(emulatorItem));
  }

  dialog->SetItems(items);
  dialog->Open();

  if (!dialog->IsConfirmed())
    return false;

  const int selectedIndex = dialog->GetSelectedItem();
  if (selectedIndex < 0 || selectedIndex >= items.Size())
    return false;

  // An empty path is the "None" entry, which forgets rather than stores
  const std::string gameClient = items[selectedIndex]->GetPath();

  if (!db.GameClients().SetGameClient(path, gameClient))
    return false;

  if (gameClient.empty())
    CLog::Log(LOGDEBUG, "GAME: Forgot the emulator for {}", CURL::GetRedacted(path));
  else
    CLog::Log(LOGDEBUG, "GAME: Remembered emulator {} for {}", gameClient, CURL::GetRedacted(path));

  return true;
}

void CGameUtils::GetInstalledGameClients(const CFileItem& file,
                                         GameClientVector& candidates,
                                         bool& bHasVfsGameClient)
{
  using namespace ADDON;

  bHasVfsGameClient = false;

  // Try to resolve path to a local file, as not all game clients support VFS
  CURL translatedUrl(CSpecialProtocol::TranslatePath(file.GetDynPath()));

  VECADDONS localAddons;
  CBinaryAddonCache& addonCache = CServiceBroker::GetBinaryAddonCache();
  addonCache.GetAddons(localAddons, AddonType::GAMEDLL);

  GetGameClients(localAddons, translatedUrl, candidates, bHasVfsGameClient);

  // Sort by name
  //! @todo Move to presentation code
  std::sort(candidates.begin(), candidates.end(),
            [](const GameClientPtr& lhs, const GameClientPtr& rhs)
            {
              std::string lhsName = lhs->Name();
              std::string rhsName = rhs->Name();

              StringUtils::ToLower(lhsName);
              StringUtils::ToLower(rhsName);

              return lhsName < rhsName;
            });
}

void CGameUtils::GetInstallableGameClients(const CFileItem& file,
                                           GameClientVector& installable,
                                           bool& bHasVfsGameClient)
{
  using namespace ADDON;

  // Try to resolve path to a local file, as not all game clients support VFS
  CURL translatedUrl(CSpecialProtocol::TranslatePath(file.GetDynPath()));

  VECADDONS remoteAddons;
  if (!CServiceBroker::GetAddonMgr().GetInstallableAddons(remoteAddons, AddonType::GAMEDLL))
    return;

  bool bVfs = false;
  GetGameClients(remoteAddons, translatedUrl, installable, bVfs);
  bHasVfsGameClient |= bVfs;

  // Sort by name
  //! @todo Move to presentation code
  std::sort(installable.begin(), installable.end(),
            [](const GameClientPtr& lhs, const GameClientPtr& rhs)
            {
              std::string lhsName = lhs->Name();
              std::string rhsName = rhs->Name();

              StringUtils::ToLower(lhsName);
              StringUtils::ToLower(rhsName);

              return lhsName < rhsName;
            });
}

void CGameUtils::GetGameClients(const ADDON::VECADDONS& addons,
                                const CURL& translatedUrl,
                                GameClientVector& candidates,
                                bool& bHasVfsGameClient)
{
  bHasVfsGameClient = false;

  const std::string extension = URIUtils::GetExtension(translatedUrl.Get());

  const bool bIsLocalFile =
      (translatedUrl.GetProtocol() == "file" || translatedUrl.GetProtocol().empty());

  for (auto& addon : addons)
  {
    GameClientPtr gameClient = std::static_pointer_cast<CGameClient>(addon);

    // Filter by extension
    if (!gameClient->IsExtensionValid(extension))
      continue;

    // Filter by VFS
    if (!bIsLocalFile && !gameClient->SupportsVFS())
    {
      bHasVfsGameClient = true;
      continue;
    }

    candidates.push_back(gameClient);
  }
}

bool CGameUtils::HasGameExtension(const std::string& path)
{
  using namespace ADDON;

  // Get filename from CURL so that top-level zip directories will become
  // normal paths:
  //
  //   zip://%2Fpath_to_zip_file.zip/  ->  /path_to_zip_file.zip
  //
  std::string filename = CURL(path).GetFileNameWithoutPath();

  // Get the file extension
  std::string extension = URIUtils::GetExtension(filename);
  if (extension.empty())
    return false;

  StringUtils::ToLower(extension);

  // Look for a game client that supports this extension
  VECADDONS gameClients;
  CBinaryAddonCache& addonCache = CServiceBroker::GetBinaryAddonCache();
  addonCache.GetInstalledAddons(gameClients, AddonType::GAMEDLL);
  for (auto& gameClient : gameClients)
  {
    GameClientPtr gc(std::static_pointer_cast<CGameClient>(gameClient));
    if (gc->IsExtensionValid(extension))
      return true;
  }

  // Check remote add-ons
  std::lock_guard<std::mutex> installableLock(m_installableMutex);
  LoadInstallableAddons();
  if (!m_installableGameAddons.empty())
  {
    for (auto& gameClient : m_installableGameAddons)
    {
      GameClientPtr gc(std::static_pointer_cast<CGameClient>(gameClient));
      if (gc->IsExtensionValid(extension))
        return true;
    }
  }

  return false;
}

std::set<std::string> CGameUtils::GetGameExtensions()
{
  using namespace ADDON;

  std::set<std::string> extensions;

  VECADDONS gameClients;
  CBinaryAddonCache& addonCache = CServiceBroker::GetBinaryAddonCache();
  addonCache.GetAddons(gameClients, AddonType::GAMEDLL);
  for (auto& gameClient : gameClients)
  {
    GameClientPtr gc(std::static_pointer_cast<CGameClient>(gameClient));
    extensions.insert(gc->GetExtensions().begin(), gc->GetExtensions().end());
  }

  // Check remote add-ons
  std::lock_guard<std::mutex> installableLock(m_installableMutex);
  LoadInstallableAddons();
  if (!m_installableGameAddons.empty())
  {
    for (auto& gameClient : m_installableGameAddons)
    {
      GameClientPtr gc(std::static_pointer_cast<CGameClient>(gameClient));
      extensions.insert(gc->GetExtensions().begin(), gc->GetExtensions().end());
    }
  }

  // Remove special libretro extensions
  extensions.erase("*");
  extensions.erase(".");
  extensions.erase("./");
  extensions.erase("/");

  return extensions;
}

std::string CGameUtils::GetBezel(const CFileItem& item)
{
  std::string bezel = item.GetArt("bezel");
  if (bezel.empty())
    bezel = item.FindLocalArt("bezel.png", true);
  return bezel;
}

std::string CGameUtils::GetGameFolder(const std::string& gamePath)
{
  // A game reaches here as the item's path or as the game client loaded it,
  // with special:// resolved and file:// dropped, and a login in a URL can
  // change. Every form has to find the same folder.
  CURL url(CSpecialProtocol::TranslatePath(gamePath));
  if (url.GetProtocol() == "file")
    url.SetProtocol("");
  const std::string path = url.GetWithoutUserDetails();

  // Leave room for the CRC within a file system's 255-byte limit on a name,
  // without splitting a UTF-8 character
  std::string name = CUtil::MakeLegalFileName(URIUtils::GetFileName(path));
  if (name.size() > MAX_NAME_BYTES)
  {
    size_t end = MAX_NAME_BYTES;
    while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80)
      --end;
    name.resize(end);
  }

  // Enough of the path to tell PS1/Worms (USA)/Worms (USA).cue from
  // Dreamcast/Worms (USA)/Worms (USA).cue, but not the drive or share above it
  std::vector<std::string> parts;
  AddPathParts(url, parts);
  const std::span<const std::string> key = std::span(parts).last(std::min(parts.size(), KEY_PARTS));

  return URIUtils::AddFileToFolder(
      GAMES_FOLDER,
      StringUtils::Format("{}_{:08x}", name, Crc32::Compute(StringUtils::Join(key, "/"))));
}

bool CGameUtils::IsStandaloneGame(const ADDON::AddonPtr& addon)
{
  using namespace ADDON;

  switch (addon->Type())
  {
    case AddonType::GAMEDLL:
    {
      return std::static_pointer_cast<GAME::CGameClient>(addon)->SupportsStandalone();
    }
    case AddonType::SCRIPT:
    {
      return addon->HasType(AddonType::GAME);
    }
    default:
      break;
  }

  return false;
}

void CGameUtils::UpdateInstallableAddons()
{
  std::lock_guard<std::mutex> installableLock(m_installableMutex);
  m_checkInstallable = true;
}

bool CGameUtils::Install(const std::string& gameClient)
{
  // If the addon isn't installed we need to install it
  bool installed = CServiceBroker::GetAddonMgr().IsAddonInstalled(gameClient);
  if (!installed)
  {
    ADDON::AddonPtr installedAddon;
    installed = ADDON::CAddonInstaller::GetInstance().InstallModal(
        gameClient, installedAddon, ADDON::InstallModalPrompt::CHOICE_NO);
    if (!installed)
    {
      CLog::Log(LOGERROR, "Game utils: Failed to install {}", gameClient);
      // "Error"
      // "Failed to install add-on."
      MESSAGING::HELPERS::ShowOKDialogText(CVariant{257}, CVariant{35256});
    }
  }

  return installed;
}

bool CGameUtils::Enable(const std::string& gameClient)
{
  bool bSuccess = true;

  if (CServiceBroker::GetAddonMgr().IsAddonDisabled(gameClient))
    bSuccess = CServiceBroker::GetAddonMgr().EnableAddon(gameClient);

  return bSuccess;
}

void CGameUtils::LoadInstallableAddons()
{
  using namespace ADDON;

  if (m_checkInstallable)
  {
    m_checkInstallable = false;
    m_installableGameAddons.clear();
    CServiceBroker::GetAddonMgr().GetInstallableAddons(m_installableGameAddons, AddonType::GAMEDLL);
  }
}

GameClientPtr CGameUtils::GetPlayingGameClient()
{
  auto gameSettingsHandle = CServiceBroker::GetGameRenderManager().RegisterGameSettingsDialog();
  if (!gameSettingsHandle)
    return {};

  // A handle is given out whether or not a game is playing, and says so with an
  // empty id rather than by being null
  const std::string gameClientId = gameSettingsHandle->GameClientID();
  if (gameClientId.empty())
    return {};

  ADDON::AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon(gameClientId, addon, ADDON::AddonType::GAMEDLL,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return {};

  return std::static_pointer_cast<CGameClient>(addon);
}

void CGameUtils::QuickSave()
{
  const GameClientPtr gameClient = GetPlayingGameClient();
  if (!gameClient)
    return;

  auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const std::string path = RETRO::CSavestateDatabase::MakeQuickSavePath(gameClient->GetGamePath());
  auto gameSettings = CServiceBroker::GetGameRenderManager().RegisterGameSettingsDialog();
  if (!path.empty() && gameSettings->UpdateSavestate(path))
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(35512),
                                          strings.Get(35513), TOAST_DISPLAY_TIME, false);
  else
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, strings.Get(35512),
                                          strings.Get(35516));
}

void CGameUtils::QuickLoad()
{
  const GameClientPtr gameClient = GetPlayingGameClient();
  if (!gameClient)
    return;

  auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const std::string path = RETRO::CSavestateDatabase::MakeQuickSavePath(gameClient->GetGamePath());
  if (path.empty() || !XFILE::CFile::Exists(path))
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(35512),
                                          strings.Get(35515), TOAST_DISPLAY_TIME, false);
    return;
  }

  auto gameSettings = CServiceBroker::GetGameRenderManager().RegisterGameSettingsDialog();
  if (gameSettings->LoadSavestate(path))
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(35512),
                                          strings.Get(35514), TOAST_DISPLAY_TIME, false);
  // Hardcore mode explains a refused load itself
  else if (!gameClient->Cheevos().IsHardcoreActive())
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, strings.Get(35512),
                                          strings.Get(35517));
}

void CGameUtils::NotifyBlockedByHardcore(uint32_t featureStringId)
{
  constexpr unsigned int TOAST_DISPLAY_TIME_MS = 5000;

  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();

  // "Hardcore mode", "{0:s} is not available". The mode heads the toast so the
  // longest feature name still fits the notification's fixed width.
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info, strings.Get(35700),
      StringUtils::Format(strings.Get(35305), strings.Get(featureStringId)), TOAST_DISPLAY_TIME_MS);
}
