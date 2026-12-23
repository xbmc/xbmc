/*
 *  Copyright (C) 2012-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"

#include "ServiceBroker.h"
#include "TextureDatabase.h"
#include "addons/AddonDatabase.h"
#include "games/database/GameDatabase.h"
#include "messaging/ApplicationMessenger.h"
#include "music/MusicDatabase.h"
#include "pvr/PVRDatabase.h"
#include "pvr/epg/EpgDatabase.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "threads/SystemClock.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "view/ViewDatabase.h"

#if defined(TARGET_POSIX)
#include "platform/posix/PlatformPosix.h"
#endif

#include <algorithm>
#include <chrono>
#include <mutex>
#include <stdexcept>

using namespace PVR;
using namespace std::chrono_literals;

namespace
{
// Connect again until a server that is starting answers, for up to two minutes
CDatabase::ConnectionState WaitForServer(CDatabase& db,
                                         const std::string& dbName,
                                         const DatabaseSettings& settings)
{
  auto state{CDatabase::ConnectionState::STATE_SERVER_STARTING};

  // At startup this runs in a job. The main thread, which switches profiles, must not be held up.
  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
    return state;

  CLog::LogF(LOGINFO, "waiting for the database server to start");

  const XbmcThreads::EndTime<> timeout{2min};
  while (state == CDatabase::ConnectionState::STATE_SERVER_STARTING && !timeout.IsTimePast())
  {
#if defined(TARGET_POSIX)
    if (CPlatformPosix::IsQuitRequested())
      break;
#endif
    KODI::TIME::Sleep(1s);
    state = db.Connect(dbName, settings, false);
  }
  return state;
}

} // namespace

CDatabaseManager::CDatabaseManager() :
  m_bIsUpgrading(false)
{
  // Initialize the addon database (must be before the addon manager is init'd)
  ADDON::CAddonDatabase db;
  if (!UpdateDatabase(db))
    throw std::runtime_error("unable to initialize the Add-On database");
}

CDatabaseManager::~CDatabaseManager() = default;

bool CDatabaseManager::Initialize()
{
  std::unique_lock lock(m_section);

  if (m_initialized)
    return false;

  m_dbDetails.clear();

  const bool rc = InitializeInternal();

  m_bIsUpgrading = false;
  m_connecting = false;
  m_initialized = true;

  return rc;
}

void CDatabaseManager::Deinitialize()
{
  std::unique_lock lock(m_section);
  m_initialized = false;
  m_bIsUpgrading = false;
  m_connecting = false;
  m_dbDetails.clear();
}

bool CDatabaseManager::InitializeInternal()
{
  CLog::LogF(LOGDEBUG, "updating databases...");

  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();

  // Ensure the addon database is ready for the current profile by running
  // its update procedure, just like the other databases.
  if (ADDON::CAddonDatabase db; !UpdateDatabase(db))
    return false;

  // NOTE: Order here is important. In particular, CTextureDatabase has to be updated
  //       before CVideoDatabase.
  if (CViewDatabase db; !UpdateDatabase(db))
    return false;
  if (KODI::GAME::CGameDatabase db; !UpdateDatabase(db))
    return false;
  if (CTextureDatabase db; !UpdateDatabase(db))
    return false;
  if (CMusicDatabase db; !UpdateDatabase(db, &advancedSettings->m_databaseMusic))
    return false;
  if (CVideoDatabase db; !UpdateDatabase(db, &advancedSettings->m_databaseVideo))
    return false;
  if (CPVRDatabase db; !UpdateDatabase(db, &advancedSettings->m_databaseTV))
    return false;
  if (CPVREpgDatabase db; !UpdateDatabase(db, &advancedSettings->m_databaseEpg))
    return false;

  CLog::LogF(LOGDEBUG, "updating databases... DONE");
  return true;
}

bool CDatabaseManager::CanOpen(const std::string &name)
{
  std::unique_lock lock(m_section);
  const auto it{m_dbDetails.find(name)};
  if (it != m_dbDetails.cend())
    return (*it).second.m_status == DBStatus::READY;

  return false; // db isn't even attempted to update yet
}

std::string CDatabaseManager::GetDatabaseNameByType(std::string_view dbType) const
{
  if (dbType.empty())
    return {};

  std::unique_lock lock(m_section);

  const auto it{std::ranges::find_if(m_dbDetails, [&dbType](const auto& db)
                                     { return db.second.m_type == dbType; })};
  if (it != m_dbDetails.cend())
    return (*it).second.m_name;

  return {};
}

bool CDatabaseManager::UpdateDatabase(CDatabase& db, DatabaseSettings* settings)
{
  const std::string name = db.GetBaseDBName();
  UpdateStatus(name, DBStatus::UPDATING);
  const bool rc = Update(db, settings ? *settings : DatabaseSettings());
  if (rc)
    UpdateStatus(name, DBStatus::READY);
  else
    UpdateStatus(name, DBStatus::FAILED);
  return rc;
}

bool CDatabaseManager::Update(CDatabase &db, const DatabaseSettings &settings)
{
  DatabaseSettings dbSettings = settings;
  db.InitSettings(dbSettings);

  int version = db.GetSchemaVersion();
  std::string latestDb = dbSettings.name;
  latestDb += std::to_string(version);

  while (version >= db.GetMinSchemaVersion())
  {
    std::string dbName = dbSettings.name;
    if (version)
      dbName += std::to_string(version);

    m_connecting = true;
    CDatabase::ConnectionState connectionState{db.Connect(dbName, dbSettings, false)};
    if (connectionState == CDatabase::ConnectionState::STATE_SERVER_STARTING)
      connectionState = WaitForServer(db, dbName, dbSettings);
    m_connecting = false;

    if (connectionState == CDatabase::ConnectionState::STATE_ERROR ||
        connectionState == CDatabase::ConnectionState::STATE_SERVER_STARTING)
    {
      return false; // unable to connect
    }
    else if (connectionState == CDatabase::ConnectionState::STATE_CONNECTED)
    {
      // Database exists, take a copy for our current version (if needed) and reopen that one
      if (version < db.GetSchemaVersion())
      {
        CLog::Log(LOGINFO, "Old database found - updating from version {} to {}", version,
                  db.GetSchemaVersion());
        m_bIsUpgrading = true;

        bool copy_fail = false;

        try
        {
          db.CopyDB(latestDb);
        }
        catch (...)
        {
          CLog::Log(LOGERROR, "Unable to copy old database {} to new version {}", dbName, latestDb);
          copy_fail = true;
        }

        db.Close();

        if (copy_fail)
          return false;

        if (db.Connect(latestDb, dbSettings, false) != CDatabase::ConnectionState::STATE_CONNECTED)
        {
          CLog::Log(LOGERROR, "Unable to open freshly copied database {}", latestDb);
          return false;
        }
      }

      // yay - we have a copy of our db, now do our worst with it
      if (UpdateVersion(db, latestDb))
      {
        UpdateDetails(db.GetBaseDBName(), db.GetType(), latestDb);
        return true;
      }

      // update failed - loop around and see if we have another one available
      db.Close();
    }

    // drop back to the previous version and try that
    version--;
  }
  // try creating a new one
  if (db.Connect(latestDb, dbSettings, true) == CDatabase::ConnectionState::STATE_CONNECTED)
  {
    UpdateDetails(db.GetBaseDBName(), db.GetType(), latestDb);
    return true;
  }

  // failed to update or open the database
  db.Close();
  CLog::Log(LOGERROR, "Unable to create new database");
  return false;
}

bool CDatabaseManager::UpdateVersion(CDatabase &db, const std::string &dbName)
{
  int version = db.GetDBVersion();
  bool bReturn = false;

  if (version < db.GetMinSchemaVersion())
  {
    CLog::Log(LOGERROR, "Can't update database {} from version {} - it's too old", dbName, version);
    return false;
  }
  else if (version < db.GetSchemaVersion())
  {
    CLog::Log(LOGINFO, "Attempting to update the database {} from version {} to {}", dbName,
              version, db.GetSchemaVersion());
    bool success = true;
    db.BeginTransaction();

    try
    {
      // drop old analytics
      db.DropAnalytics();
    }
    catch (...)
    {
      success = false;
    }
    if (!success)
    {
      CLog::Log(LOGERROR, "Exception dropping old analytics from {}", dbName);
      db.RollbackTransaction();
      return false;
    }

    // The base commit alone: an override may read the views, which are gone until CreateAnalytics().
    db.CDatabase::CommitTransaction();
    db.BeginTransaction();

    try
    {
      // update table(s), recreate analytics, update version
      db.UpdateTables(version);
      db.CreateAnalytics();
      db.UpdateVersionNumber();
    }
    catch (...)
    {
      CLog::Log(LOGERROR, "Exception updating database {} from version {} to {}", dbName, version,
                db.GetSchemaVersion());
      success = false;
    }
    if (!success)
    {
      CLog::Log(LOGERROR, "Error updating database {} from version {} to {}", dbName, version,
                db.GetSchemaVersion());
      db.RollbackTransaction();
      return false;
    }
    bReturn = db.CommitTransaction();
    CLog::Log(LOGINFO, "Update to version {} successful", db.GetSchemaVersion());
  }
  else if (version > db.GetSchemaVersion())
  {
    bReturn = false;
    CLog::Log(LOGERROR,
              "Can't open the database {} as it is a NEWER version than what we were expecting?",
              dbName);
  }
  else
  {
    bReturn = true;
    CLog::Log(LOGINFO, "Running database version {}", dbName);
  }

  return bReturn;
}

void CDatabaseManager::UpdateStatus(const std::string& basename, DBStatus status)
{
  std::unique_lock lock(m_section);
  m_dbDetails[basename].m_status = status;
}

void CDatabaseManager::UpdateDetails(const std::string& basename,
                                     const std::string& type,
                                     const std::string& name)
{
  std::unique_lock lock(m_section);
  auto& entry{m_dbDetails[basename]};
  entry.m_type = type;
  entry.m_name = name;
}

void CDatabaseManager::LocalizationChanged()
{
  std::unique_lock lock(m_section);

  // update video version type table after language changed
  CVideoDatabase videodb;
  if (videodb.Open())
  {
    videodb.UpdateVideoVersionTypeTable();
    CLog::Log(LOGDEBUG, "{}, Video version type table updated for new language settings",
              __FUNCTION__);
  }
}
