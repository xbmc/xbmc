/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceManager.h"

#include "ContextMenuManager.h"
#include "DatabaseManager.h"
#include "PlayListPlayer.h"
#include "addons/AddonManager.h"
#include "addons/BinaryAddonCache.h"
#include "addons/ExtsMimeSupportList.h"
#include "addons/RepositoryUpdater.h"
#include "addons/Service.h"
#include "addons/VFSEntry.h"
#include "addons/binary-addons/BinaryAddonManager.h"
#include "cores/DataCacheCore.h"
#include "cores/RetroPlayer/guibridge/GUIGameRenderManager.h"
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "favourites/FavouritesService.h"
#include "games/GameServices.h"
#include "games/controllers/ControllerManager.h"
#include "input/InputManager.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "interfaces/python/XBPython.h"
#include "language/LanguageLoader.h"
#include "network/Network.h"
#include "peripherals/Peripherals.h"
#if defined(HAS_FILESYSTEM_SMB)
#include "network/IWSDiscovery.h"
#if defined(TARGET_WINDOWS)
#include "platform/win32/network/WSDiscoveryWin32.h"
#else // !defined(TARGET_WINDOWS)
#include "platform/posix/filesystem/SMBWSDiscovery.h"
#endif // defined(TARGET_WINDOWS)
#endif // HAS_FILESYSTEM_SMB
#include "powermanagement/PowerManager.h"
#include "profiles/ProfileManager.h"
#include "pvr/PVRManager.h"
#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
#include "storage/DetectDVDType.h"
#endif
#include "pictures/SlideShowDelegator.h"
#include "storage/MediaManager.h"
#include "utils/FileExtensionProvider.h"
#include "utils/log.h"
#include "weather/WeatherManager.h"

#include <memory>

using namespace KODI;

CServiceManager::CServiceManager()
  : m_fileExtensionProvider(std::make_unique<CFileExtensionProvider>())
{
}

CServiceManager::~CServiceManager()
{
  if (init_level > 2)
    DeinitStageThree();
  if (init_level > 1)
    DeinitStageTwo();
  if (init_level > 0)
    DeinitStageOne();
}

bool CServiceManager::InitForTesting()
{
  m_network = CNetworkBase::GetNetwork();

  m_databaseManager = std::make_unique<CDatabaseManager>();

  m_binaryAddonManager = std::make_unique<ADDON::CBinaryAddonManager>();
  m_addonMgr = std::make_unique<ADDON::CAddonMgr>();
  if (!m_addonMgr->Init())
  {
    CLog::Log(LOGFATAL, "CServiceManager::{}: Unable to start CAddonMgr", __FUNCTION__);
    return false;
  }
  m_dataCacheCore = std::make_unique<CDataCacheCore>();

  m_extsMimeSupportList = std::make_unique<ADDONS::CExtsMimeSupportList>(*m_addonMgr);
  m_fileExtensionProvider->Initialize(*m_addonMgr);

  m_mediaManager = std::make_unique<CMediaManager>();

  init_level = 1;
  return true;
}

void CServiceManager::DeinitTesting()
{
  init_level = 0;
  m_mediaManager.reset();
  m_fileExtensionProvider->Deinitialize();
  m_extsMimeSupportList.reset();
  m_dataCacheCore.reset();
  m_binaryAddonManager.reset();
  m_addonMgr.reset();
  m_databaseManager.reset();
  m_network.reset();
}

bool CServiceManager::InitStageOne()
{
  m_Platform.reset(CPlatform::CreateInstance());
  if (!m_Platform->InitStageOne())
    return false;

#ifdef HAS_PYTHON
  m_XBPython = std::make_unique<XBPython>();
  CScriptInvocationManager::GetInstance().RegisterLanguageInvocationHandler(m_XBPython.get(),
                                                                            ".py");
#endif

  m_playlistPlayer = std::make_unique<PLAYLIST::CPlayListPlayer>();
  m_slideShowDelegator = std::make_unique<CSlideShowDelegator>();

  m_network = CNetworkBase::GetNetwork();

  init_level = 1;
  return true;
}

bool CServiceManager::InitStageTwo(const std::string& profilesUserDataFolder)
{
#ifdef HAS_PYTHON
  // checked here rather than at construction so the failure reaches kodi.log
  if (!m_XBPython->BindingModulesLoaded())
  {
    CLog::Log(LOGFATAL, "CServiceManager::{}: Unable to initialize the python binding modules",
              __FUNCTION__);
    return false;
  }
#endif

  // Initialize the addon database (must be before the addon manager is init'd)
  try
  {
    m_databaseManager = std::make_unique<CDatabaseManager>();
  }
  catch (...)
  {
    CLog::Log(LOGFATAL, "CServiceManager::{}: Unable to start CDatabaseManager", __FUNCTION__);
    return false;
  }

  m_binaryAddonManager = std::make_unique<
      ADDON::
          CBinaryAddonManager>(); /* Need to constructed before, GetRunningInstance() of binary CAddonDll need to call them */
  m_addonMgr = std::make_unique<ADDON::CAddonMgr>();
  if (!m_addonMgr->Init())
  {
    CLog::Log(LOGFATAL, "CServiceManager::{}: Unable to start CAddonMgr", __FUNCTION__);
    return false;
  }

  auto& languageLoader{KODI::LANGUAGE::CLanguageLoader::GetInstance()};
  m_addonMgr->Events().Subscribe(&languageLoader, [&languageLoader](const ADDON::AddonEvent& event)
                                 { languageLoader.OnAddonEvent(event); });

  auto& invocationManager{CScriptInvocationManager::GetInstance()};
  m_addonMgr->Events().Subscribe(&invocationManager,
                                 [&invocationManager](const ADDON::AddonEvent& event)
                                 { invocationManager.OnAddonEvent(event); });

  m_repositoryUpdater = std::make_unique<ADDON::CRepositoryUpdater>(*m_addonMgr);

  m_extsMimeSupportList = std::make_unique<ADDONS::CExtsMimeSupportList>(*m_addonMgr);

  m_vfsAddonCache = std::make_unique<ADDON::CVFSAddonCache>();
  m_vfsAddonCache->Init();

  m_PVRManager = std::make_unique<PVR::CPVRManager>();

  m_dataCacheCore = std::make_unique<CDataCacheCore>();

  m_binaryAddonCache = std::make_unique<ADDON::CBinaryAddonCache>();
  m_binaryAddonCache->Init();

  m_favouritesService = std::make_unique<CFavouritesService>(profilesUserDataFolder);

  m_serviceAddons = std::make_unique<ADDON::CServiceAddonManager>(*m_addonMgr);

  m_contextMenuManager = std::make_unique<CContextMenuManager>(*m_addonMgr);

  m_gameControllerManager = std::make_unique<GAME::CControllerManager>(*m_addonMgr);
  m_inputManager = std::make_unique<CInputManager>();
  m_inputManager->InitializeInputs();

  m_peripherals =
      std::make_unique<PERIPHERALS::CPeripherals>(*m_inputManager, *m_gameControllerManager);

  m_gameRenderManager = std::make_unique<RETRO::CGUIGameRenderManager>();

  m_fileExtensionProvider->Initialize(*m_addonMgr);

  m_powerManager = std::make_unique<CPowerManager>();
  m_powerManager->Initialize();
  m_powerManager->SetDefaults();

  m_weatherManager = std::make_unique<CWeatherManager>(*m_addonMgr);

  m_mediaManager = std::make_unique<CMediaManager>();
  m_mediaManager->Initialize();

#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  m_DetectDVDType = std::make_unique<MEDIA_DETECT::CDetectDVDMedia>();
#endif

#if defined(HAS_FILESYSTEM_SMB)
  m_WSDiscovery = WSDiscovery::IWSDiscovery::GetInstance();
#endif

  if (!m_Platform->InitStageTwo())
    return false;

  init_level = 2;
  return true;
}

// stage 3 is called after successful initialization of WindowManager
bool CServiceManager::InitStageThree(const std::shared_ptr<CProfileManager>& profileManager)
{
#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  // Start Thread for DVD Mediatype detection
  CLog::Log(LOGINFO, "[Media Detection] starting service for optical media detection");
  m_DetectDVDType->Create(false);
#endif

  // Peripherals depends on strings being loaded before stage 3
  m_peripherals->Initialise();

  m_gameServices = std::make_unique<GAME::CGameServices>(
      *m_gameControllerManager, *m_gameRenderManager, *m_peripherals, *m_inputManager, *m_addonMgr,
      *m_fileExtensionProvider);
  m_gameServices->Initialize();

  m_contextMenuManager->Init();

  // Init PVR manager after login, not already on login screen
  if (!profileManager->UsingLoginScreen())
    m_PVRManager->Init();

  m_playerCoreFactory = std::make_unique<CPlayerCoreFactory>(*profileManager);

  if (!m_Platform->InitStageThree())
    return false;

  init_level = 3;

  m_mediaManager->ScanForPresentMedia();
  return true;
}

void CServiceManager::DeinitStageThree()
{
  if (init_level < 3)
    return;

  init_level = 2;
#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  m_DetectDVDType->StopThread();
  m_DetectDVDType.reset();
#endif
  m_playerCoreFactory.reset();
  m_PVRManager->Deinit();
  m_contextMenuManager->Deinit();
  m_gameServices->Deinitialize();
  m_gameServices.reset();
  m_peripherals->Clear();

  m_Platform->DeinitStageThree();
}

void CServiceManager::DeinitStageTwo()
{
  if (init_level < 2)
    return;

  init_level = 1;

#if defined(HAS_FILESYSTEM_SMB)
  m_WSDiscovery.reset();
#endif

  m_weatherManager.reset();
  m_powerManager.reset();
  m_fileExtensionProvider->Deinitialize();
  m_gameRenderManager.reset();
  m_peripherals.reset();
  m_inputManager.reset();
  m_gameControllerManager.reset();
  m_contextMenuManager.reset();
  m_serviceAddons.reset();
  m_favouritesService.reset();
  m_binaryAddonCache.reset();
  m_dataCacheCore.reset();
  m_PVRManager.reset();
  m_extsMimeSupportList.reset();
  m_vfsAddonCache.reset();
  m_repositoryUpdater.reset();
  m_binaryAddonManager.reset();
  m_addonMgr->Events().Unsubscribe(&KODI::LANGUAGE::CLanguageLoader::GetInstance());
  m_addonMgr->Events().Unsubscribe(&CScriptInvocationManager::GetInstance());
  m_addonMgr.reset();
  m_databaseManager.reset();

  m_mediaManager->Stop();
  m_mediaManager.reset();

  m_Platform->DeinitStageTwo();
}

void CServiceManager::DeinitStageOne()
{
  if (init_level < 1)
    return;

  init_level = 0;

  m_network.reset();
  m_playlistPlayer.reset();
  m_slideShowDelegator.reset();
#ifdef HAS_PYTHON
  CScriptInvocationManager::GetInstance().UnregisterLanguageInvocationHandler(m_XBPython.get());
  // a script left running can still call into it from its own thread
  if (m_XBPython->IsPythonLeftRunning())
    static_cast<void>(m_XBPython.release());
  else
    m_XBPython.reset();
#endif

  m_Platform->DeinitStageOne();
  m_Platform.reset();
}

#if defined(HAS_FILESYSTEM_SMB)
WSDiscovery::IWSDiscovery& CServiceManager::GetWSDiscovery()
{
  return *m_WSDiscovery;
}
#endif

ADDON::CAddonMgr& CServiceManager::GetAddonMgr()
{
  return *m_addonMgr;
}

ADDONS::CExtsMimeSupportList& CServiceManager::GetExtsMimeSupportList()
{
  return *m_extsMimeSupportList;
}

ADDON::CBinaryAddonCache& CServiceManager::GetBinaryAddonCache()
{
  return *m_binaryAddonCache;
}

ADDON::CBinaryAddonManager& CServiceManager::GetBinaryAddonManager()
{
  return *m_binaryAddonManager;
}

ADDON::CVFSAddonCache& CServiceManager::GetVFSAddonCache()
{
  return *m_vfsAddonCache;
}

ADDON::CServiceAddonManager& CServiceManager::GetServiceAddons()
{
  return *m_serviceAddons;
}

ADDON::CRepositoryUpdater& CServiceManager::GetRepositoryUpdater()
{
  return *m_repositoryUpdater;
}

#ifdef HAS_PYTHON
XBPython& CServiceManager::GetXBPython()
{
  return *m_XBPython;
}
#endif

#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
MEDIA_DETECT::CDetectDVDMedia& CServiceManager::GetDetectDVDMedia()
{
  return *m_DetectDVDType;
}
#endif

PVR::CPVRManager& CServiceManager::GetPVRManager()
{
  return *m_PVRManager;
}

CContextMenuManager& CServiceManager::GetContextMenuManager()
{
  return *m_contextMenuManager;
}

CDataCacheCore& CServiceManager::GetDataCacheCore()
{
  return *m_dataCacheCore;
}

CPlatform& CServiceManager::GetPlatform()
{
  return *m_Platform;
}

PLAYLIST::CPlayListPlayer& CServiceManager::GetPlaylistPlayer()
{
  return *m_playlistPlayer;
}

GAME::CControllerManager& CServiceManager::GetGameControllerManager()
{
  return *m_gameControllerManager;
}

GAME::CGameServices& CServiceManager::GetGameServices()
{
  return *m_gameServices;
}

KODI::RETRO::CGUIGameRenderManager& CServiceManager::GetGameRenderManager()
{
  return *m_gameRenderManager;
}

PERIPHERALS::CPeripherals& CServiceManager::GetPeripherals()
{
  return *m_peripherals;
}

CFavouritesService& CServiceManager::GetFavouritesService()
{
  return *m_favouritesService;
}

CInputManager& CServiceManager::GetInputManager()
{
  return *m_inputManager;
}

CFileExtensionProvider& CServiceManager::GetFileExtensionProvider()
{
  return *m_fileExtensionProvider;
}

CPowerManager& CServiceManager::GetPowerManager()
{
  return *m_powerManager;
}

CNetworkBase& CServiceManager::GetNetwork()
{
  return *m_network;
}

CWeatherManager& CServiceManager::GetWeatherManager()
{
  return *m_weatherManager;
}

CPlayerCoreFactory& CServiceManager::GetPlayerCoreFactory()
{
  return *m_playerCoreFactory;
}

CDatabaseManager& CServiceManager::GetDatabaseManager()
{
  return *m_databaseManager;
}

CMediaManager& CServiceManager::GetMediaManager()
{
  return *m_mediaManager;
}

CSlideShowDelegator& CServiceManager::GetSlideShowDelegator()
{
  return *m_slideShowDelegator;
}
