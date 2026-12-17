/*
 *  Copyright (C) 2021- Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SMBWSDiscovery.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "interfaces/AnnouncementManager.h"
#include "network/IWSDiscovery.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/posix/filesystem/SMBWSDiscoveryListener.h"
#include "platform/posix/filesystem/SMBWSDiscoveryUtils.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace std::chrono;
using namespace WSDiscovery;

namespace WSDiscovery
{
std::unique_ptr<IWSDiscovery> IWSDiscovery::GetInstance()
{
  return std::make_unique<WSDiscovery::CWSDiscoveryPosix>();
}

std::atomic<bool> CWSDiscoveryPosix::m_isInitialized{false};

CWSDiscoveryPosix::CWSDiscoveryPosix()
{
  // Set our wsd_instance ID to seconds since epoch
  auto epochduration = system_clock::now().time_since_epoch();
  wsd_instance_id = epochduration.count() * system_clock::period::num / system_clock::period::den;

  m_WSDListenerUDP = std::make_unique<CWSDiscoveryListenerUDP>();
  m_isInitialized = true;
}

CWSDiscoveryPosix::~CWSDiscoveryPosix()
{
  StopServices(true);
}

bool CWSDiscoveryPosix::StopServices(bool bWait)
{
  m_WSDListenerUDP->Stop(bWait);

  return true;
}

bool CWSDiscoveryPosix::StartServices()
{
  m_WSDListenerUDP->Start();

  return true;
}

bool CWSDiscoveryPosix::IsRunning()
{
  return m_WSDListenerUDP->IsRunning();
}

bool CWSDiscoveryPosix::GetServerList(CFileItemList& items)
{
  m_listed = true;
  {
    std::unique_lock lock(m_critWSD);

    for (const auto& host : GetServerHosts(m_vecWSDInfo))
    {
      CFileItemPtr pItem = std::make_shared<CFileItem>(host);
      pItem->SetPath("smb://" + host + '/');
      pItem->SetFolder(true);
      items.Add(pItem);
    }
  }
  return true;
}

bool CWSDiscoveryPosix::GetCached(const std::string& strHostName, std::string& strIpAddress)
{
  const std::string match = strHostName + "/";

  std::unique_lock lock(m_critWSD);
  for (const auto& item : m_vecWSDInfo)
  {
    if (!item.computer.empty() && StringUtils::StartsWithNoCase(item.computer, match))
    {
      strIpAddress = item.xaddrs_host;
      CLog::Log(LOGDEBUG, LOGWSDISCOVERY, "CWSDiscoveryPosix::Lookup - {} -> {}", strHostName,
                strIpAddress);
      return true;
    }
  }

  return false;
}

void CWSDiscoveryPosix::SetItems(std::vector<wsd_req_info> entries)
{
  bool changed = false;
  {
    std::unique_lock lock(m_critWSD);
    changed = GetServerHosts(entries) != GetServerHosts(m_vecWSDInfo);
    m_vecWSDInfo = std::move(entries);
  }

  // Refreshes smb:// if it is open, as the mDNS servers do
  if (changed && m_listed)
  {
    if (const auto announcer = CServiceBroker::GetAnnouncementManager(); announcer)
      announcer->Announce(
          ANNOUNCEMENT::SourcesEvent{ANNOUNCEMENT::EVENT::SOURCES::Updated{"smb://"}});
  }
}
} // namespace WSDiscovery
