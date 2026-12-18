/*
 *  Copyright (C) 2015-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RepositoryUpdater.h"

#include "ServiceBroker.h"
#include "TextureDatabase.h"
#include "addons/AddonDatabase.h"
#include "addons/AddonEvents.h"
#include "addons/AddonInstaller.h"
#include "addons/AddonManager.h"
#include "addons/AddonSystemSettings.h"
#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "dialogs/GUIDialogExtendedProgressBar.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "events/AddonManagementEvent.h"
#include "events/EventLog.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "jobs/JobManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/ProgressJob.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <mutex>
#include <vector>

#include <fmt/chrono.h>

using namespace std::chrono_literals;

namespace ADDON
{

class CRepositoryUpdateJob : public CProgressJob
{
public:
  CRepositoryUpdateJob(const RepositoryPtr& repo, std::shared_ptr<std::atomic<bool>> showProgress)
    : m_repo(repo),
      m_showProgress(std::move(showProgress))
  {
  }
  ~CRepositoryUpdateJob() override = default;
  bool DoWork() override;
  const RepositoryPtr& GetAddon() const { return m_repo; }
  using CProgressJob::SetProgressBar;

private:
  const RepositoryPtr m_repo;
  const std::shared_ptr<std::atomic<bool>> m_showProgress;
};

static void SetProgressIndicator(CRepositoryUpdateJob* job)
{
  auto dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogExtendedProgressBar>(
          WINDOW_DIALOG_EXT_PROGRESS);
  if (dialog)
    job->SetProgressBar(
        dialog->GetHandle(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24092)));
}

bool CRepositoryUpdateJob::DoWork()
{
  if (m_showProgress->load())
    SetProgressIndicator(this);

  CLog::Log(LOGDEBUG, "CRepositoryUpdateJob[{}] checking for updates.", m_repo->ID());
  CAddonDatabase database;
  database.Open();

  std::string oldChecksum;
  if (database.GetRepoChecksum(m_repo->ID(), oldChecksum) == -1)
    oldChecksum = "";

  const CAddonDatabase::RepoUpdateData updateData{database.GetRepoUpdateData(m_repo->ID())};
  if (updateData.lastCheckedVersion != m_repo->Version())
    oldChecksum = "";

  std::string newChecksum;
  std::vector<AddonInfoPtr> addons;
  int recheckAfter;
  auto status = m_repo->FetchIfChanged(oldChecksum, newChecksum, addons, recheckAfter);

  database.SetRepoUpdateData(
      m_repo->ID(), CAddonDatabase::RepoUpdateData(
                        CDateTime::GetCurrentDateTime(), m_repo->Version(),
                        CDateTime::GetCurrentDateTime() + CDateTimeSpan(0, 0, 0, recheckAfter)));

  MarkFinished();

  if (status == CRepository::FetchStatus::FETCH_ERROR)
    return false;

  if (status == CRepository::FetchStatus::NOT_MODIFIED)
  {
    CLog::Log(LOGDEBUG, "CRepositoryUpdateJob[{}] checksum not changed.", m_repo->ID());
    return true;
  }

  //Invalidate art.
  {
    CTextureDatabase textureDB;
    textureDB.Open();
    textureDB.BeginMultipleExecute();

    for (const auto& addon : addons)
    {
      AddonPtr oldAddon;
      if (CServiceBroker::GetAddonMgr().FindInstallableById(addon->ID(), oldAddon) && oldAddon &&
          addon->Version() > oldAddon->Version())
      {
        if (!oldAddon->Icon().empty() || !oldAddon->Art().empty() ||
            !oldAddon->Screenshots().empty())
          CLog::Log(LOGDEBUG, "CRepository: invalidating cached art for '{}'", addon->ID());

        if (!oldAddon->Icon().empty())
          textureDB.InvalidateCachedTexture(oldAddon->Icon());

        for (const auto& path : oldAddon->Screenshots())
          textureDB.InvalidateCachedTexture(path);

        for (const auto& [_, arturl] : oldAddon->Art())
          textureDB.InvalidateCachedTexture(arturl);
      }
    }
    textureDB.CommitMultipleExecute();
  }

  database.UpdateRepositoryContent(m_repo->ID(), m_repo->Version(), newChecksum, addons);
  return true;
}

CRepositoryUpdater::CRepositoryUpdater(CAddonMgr& addonMgr) : m_timer(this), m_addonMgr(addonMgr)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->RegisterCallback(
      this, {CSettings::SETTING_ADDONS_AUTOUPDATES});
}

void CRepositoryUpdater::Start()
{
  m_addonMgr.Events().Subscribe(this,
                                [this](const ADDON::AddonEvent& event)
                                {
                                  if (typeid(event) == typeid(ADDON::AddonEvents::Enabled))
                                  {
                                    if (m_addonMgr.HasType(event.addonId, AddonType::REPOSITORY))
                                      ScheduleUpdate(UpdateScheduleType::First);
                                  }
                                });
  ScheduleUpdate(UpdateScheduleType::First);
}

CRepositoryUpdater::~CRepositoryUpdater()
{
  // Unregister settings
  CServiceBroker::GetSettingsComponent()->GetSettings()->UnregisterCallback(this);

  m_addonMgr.Events().Unsubscribe(this);
}

void CRepositoryUpdater::OnJobComplete(unsigned int jobID, bool success, CJob* job)
{
  std::unique_lock lock(m_criticalSection);
  const auto* updateJob = static_cast<const CRepositoryUpdateJob*>(job);
  m_jobs.erase(updateJob->GetAddon()->ID());
  if (m_jobs.empty())
  {
    CLog::Log(LOGDEBUG, "CRepositoryUpdater: done.");
    m_doneEvent.Set();

    // Installing an update can wait for the main thread (the skin in use is unloaded first), and
    // the main thread takes this lock in CheckForUpdates().
    lock.unlock();

    VECADDONS updates = m_addonMgr.GetAvailableUpdates();

    if (!updates.empty() &&
        CAddonSystemSettings::GetInstance().GetAddonAutoUpdateMode() == AUTO_UPDATES_NOTIFY)
    {
      if (updates.size() == 1)
        CGUIDialogKaiToast::QueueNotification(
            updates[0]->Icon(), updates[0]->Name(),
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24068),
            TOAST_DISPLAY_TIME, false, TOAST_DISPLAY_TIME);
      else
        CGUIDialogKaiToast::QueueNotification(
            "", CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24001),
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24061),
            TOAST_DISPLAY_TIME, false, TOAST_DISPLAY_TIME);

      auto eventLog = CServiceBroker::GetEventLog();
      for (const auto& addon : updates)
      {
        if (eventLog)
          eventLog->Add(std::make_shared<CAddonManagementEvent>(addon, 24068));
      }
    }

    if (CAddonSystemSettings::GetInstance().GetAddonAutoUpdateMode() == AUTO_UPDATES_ON)
    {
      m_addonMgr.CheckAndInstallAddonUpdates(false);
    }

    ScheduleUpdate(UpdateScheduleType::Regular);

    m_events.Publish(RepositoryUpdated{});
  }
}

bool CRepositoryUpdater::CheckForUpdates(bool showProgress)
{
  VECADDONS addons;
  if (m_addonMgr.GetAddons(addons, AddonType::REPOSITORY) && !addons.empty())
  {
    std::unique_lock lock(m_criticalSection);
    for (const auto& addon : addons)
      CheckForUpdates(std::static_pointer_cast<ADDON::CRepository>(addon), showProgress);

    return true;
  }

  return false;
}

void CRepositoryUpdater::CheckForUpdates(const ADDON::RepositoryPtr& repo, bool showProgress)
{
  std::unique_lock lock(m_criticalSection);
  if (IsSleeping())
  {
    CLog::LogF(LOGDEBUG, "Repository update check postponed. System is sleeping.");
    return;
  }

  // Jobs tracked while the job manager was stopped can never complete; drop
  // them so their flags are not reused below.
  if (!CServiceBroker::GetJobManager()->IsRunning())
    m_jobs.clear();

  const auto job = m_jobs.find(repo->ID());

  if (job == m_jobs.end())
  {
    auto showProgressFlag = std::make_shared<std::atomic<bool>>(showProgress);
    auto* updatJob = new CRepositoryUpdateJob(repo, showProgressFlag);
    m_jobs.emplace(repo->ID(), std::move(showProgressFlag));
    m_doneEvent.Reset();
    // AddJob deletes the job and returns 0 when the job manager is shutting down
    if (CServiceBroker::GetJobManager()->AddJob(updatJob, this, CJob::PRIORITY_LOW) == 0)
    {
      m_jobs.erase(repo->ID());
      if (m_jobs.empty())
        m_doneEvent.Set();
    }
  }
  else if (showProgress)
  {
    // The job reads the flag once when it starts; one already running will
    // not pick this up.
    job->second->store(true);
  }
}

void CRepositoryUpdater::Await()
{
  // Jobs aborted at shutdown never reach OnJobComplete(), so once the job
  // manager has stopped there is nothing left to wait for.
  while (CServiceBroker::GetJobManager()->IsRunning() && !m_doneEvent.Wait(100ms))
  {
  }
}

void CRepositoryUpdater::OnTimeout()
{
  //workaround
  if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO ||
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_GAME ||
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_SLIDESHOW)
  {
    CLog::Log(LOGDEBUG,"CRepositoryUpdater: busy playing. postponing scheduled update");
    m_timer.RestartAsync(2min);
    return;
  }

  CLog::Log(LOGDEBUG,"CRepositoryUpdater: running scheduled update");
  // ScheduleUpdate() holds m_criticalSection while it waits for this callback
  CServiceBroker::GetJobManager()->Submit([this] { CheckForUpdates(); });
}

void CRepositoryUpdater::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting->GetId() == CSettings::SETTING_ADDONS_AUTOUPDATES)
    ScheduleUpdate(UpdateScheduleType::First);
}

CDateTime CRepositoryUpdater::LastUpdated() const
{
  VECADDONS repos;
  if (!m_addonMgr.GetAddons(repos, AddonType::REPOSITORY) || repos.empty())
    return CDateTime();

  CAddonDatabase db;
  db.Open();
  std::vector<CDateTime> updateTimes;
  std::ranges::transform(repos, std::back_inserter(updateTimes),
                         [&](const AddonPtr& repo)
                         {
                           const auto updateData = db.GetRepoUpdateData(repo->ID());
                           if (updateData.lastCheckedAt.IsValid() &&
                               updateData.lastCheckedVersion == repo->Version())
                             return updateData.lastCheckedAt;
                           return CDateTime();
                         });

  return *std::ranges::min_element(updateTimes);
}

CDateTime CRepositoryUpdater::ClosestNextCheck() const
{
  VECADDONS repos;
  if (!m_addonMgr.GetAddons(repos, AddonType::REPOSITORY) || repos.empty())
    return CDateTime();

  CAddonDatabase db;
  db.Open();
  std::vector<CDateTime> nextCheckTimes;
  std::ranges::transform(repos, std::back_inserter(nextCheckTimes),
                         [&](const AddonPtr& repo)
                         {
                           const auto updateData = db.GetRepoUpdateData(repo->ID());
                           if (updateData.nextCheckAt.IsValid() &&
                               updateData.lastCheckedVersion == repo->Version())
                             return updateData.nextCheckAt;
                           return CDateTime();
                         });

  return *std::ranges::min_element(nextCheckTimes);
}

void CRepositoryUpdater::ScheduleUpdate(UpdateScheduleType scheduleType)
{
  using namespace std::chrono;

  std::unique_lock lock(m_criticalSection);
  m_timer.Stop(true);

  if (CAddonSystemSettings::GetInstance().GetAddonAutoUpdateMode() == AUTO_UPDATES_NEVER)
    return;

  if (!m_addonMgr.HasAddons(AddonType::REPOSITORY))
    return;

  milliseconds delta{1};
  const auto nextCheck = ClosestNextCheck();
  if (nextCheck.IsValid())
  {
    // Repos were already checked once and we know when to check next.
    // delta must be positive and not zero (m_timer.Start() ignores 0 wait time)
    delta = std::max<milliseconds>(
        delta, seconds((nextCheck - CDateTime::GetCurrentDateTime()).GetSecondsTotal()));
    CLog::Log(LOGDEBUG, "CRepositoryUpdater: closest next update check at {} (in {})",
              nextCheck.GetAsLocalizedDateTime(), duration_cast<seconds>(delta));
  }

  if (scheduleType == UpdateScheduleType::Regular)
  {
    // Enforce minimum hold-off time of 1 hour between regular updates - this is especially
    // important to handle all sorts of failure cases (e.g., failure to update the add-on database)
    // that would otherwise lead to an immediate new update attempt and continuous hammering of the servers.
    delta = std::max<milliseconds>(hours(1), delta);
  }

  CLog::Log(LOGDEBUG, "CRepositoryUpdater: checking in {}", delta);

  if (!m_timer.Start(delta))
    CLog::Log(LOGERROR,"CRepositoryUpdater: failed to start timer");
}
}
