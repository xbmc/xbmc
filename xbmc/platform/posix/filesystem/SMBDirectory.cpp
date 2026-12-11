/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

/*
* know bugs:
* - when opening a server for the first time with ip address and the second time
*   with server name, access to the server is denied.
* - when browsing entire network, user can't go back one step
*   share = smb://, user selects a workgroup, user selects a server.
*   doing ".." will go back to smb:// (entire network) and not to workgroup list.
*
* debugging is set to a max of 10 for release builds (see local.h)
*/

#include "SMBDirectory.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "PasswordManager.h"
#include "ServiceBroker.h"
#include "filesystem/PlatformFileSystem.h"
#include "network/DNSNameCache.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include "platform/posix/filesystem/SMBWSDiscovery.h"
#include "platform/posix/filesystem/SMBZeroconfServers.h"

#if defined(HAS_ZEROCONF)
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "network/ZeroconfBrowser.h"
#endif

#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <libsmbclient.h>

using namespace XFILE;

namespace
{

KODI::TIME::FileTime GetDirEntryTime(const struct stat& st)
{
  int64_t timeDate = 0;

  // only stat files that can give proper responses
  if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))
  {
    // if modification date is missing, use create date
    timeDate = (st.st_mtime == 0) ? st.st_ctime : st.st_mtime;
  }

  KODI::TIME::FileTime fileTime{};
  KODI::TIME::FileTime localTime{};
  KODI::TIME::TimeTToFileTime(timeDate, &fileTime);
  KODI::TIME::FileTimeToLocalFileTime(&fileTime, &localTime);

  return localTime;
}

bool CanDiscoverServers()
{
  if (const auto settingsComponent = CServiceBroker::GetSettingsComponent(); settingsComponent)
    if (const auto settings = settingsComponent->GetSettings(); settings)
      // Check WS-Discovery daemon enabled, if not return as smb:// cant be handled further
      return settings->GetBool(CSettings::SETTING_SERVICES_WSDISCOVERY);

  return false;
}

#if defined(HAS_ZEROCONF)
constexpr std::string_view SMB_SERVICE_TYPE = "_smb._tcp.";

//! Get the SMB services announced over mDNS/DNS-SD
std::vector<SMBZeroconfService> FindZeroconfServices()
{
  CZeroconfBrowser& browser = *CZeroconfBrowser::GetInstance();
  // Started with the network services, this only matters if it was stopped since
  browser.Start();

  std::vector<SMBZeroconfService> services;
  for (const auto& service : browser.GetFoundServices())
  {
    if (service.GetType() == SMB_SERVICE_TYPE)
      services.push_back({service.GetName(), service.GetDomain()});
  }
  return services;
}

//! Resolve an SMB service, up to a timeout
std::optional<SMBZeroconfServer> ResolveZeroconfService(const SMBZeroconfService& smbService)
{
  CZeroconfBrowser::ZeroconfService service(smbService.name, std::string(SMB_SERVICE_TYPE),
                                            smbService.domain);
  if (!CZeroconfBrowser::GetInstance()->ResolveService(service))
  {
    CLog::LogF(LOGDEBUG, "Could not resolve SMB server '{}'", smbService.name);
    return std::nullopt;
  }
  return SMBZeroconfServer{service.GetName(), service.GetIP(), service.GetPort()};
}

CSMBZeroconfServers& GetZeroconfServers()
{
  static CSMBZeroconfServers servers(
      FindZeroconfServices, ResolveZeroconfService,
      [](std::function<void()> work)
      {
        if (const auto jobManager = CServiceBroker::GetJobManager(); jobManager)
          jobManager->Submit(std::move(work));
      },
      []
      {
        // Refreshes smb:// if it is open
        if (const auto announcer = CServiceBroker::GetAnnouncementManager(); announcer)
          announcer->Announce(
              ANNOUNCEMENT::SourcesEvent{ANNOUNCEMENT::EVENT::SOURCES::Updated{"smb://"}});
      });
  // From the first listing on, services found or lost later update it, also while it is open
  [[maybe_unused]] static const bool watching = []
  {
    CZeroconfBrowser::GetInstance()->SetServicesChangedCallback(
        [] { GetZeroconfServers().Refresh(); });
    return true;
  }();
  return servers;
}

/*!
 * \brief Add the SMB servers announced over mDNS/DNS-SD that are not listed yet.
 *
 * Samba with Avahi, macOS and most NAS announce _smb._tcp, but only answer WS-Discovery
 * if that is installed or enabled separately. They are resolved in the background, so this
 * adds the servers resolved so far.
 */
void AddZeroconfServers(CFileItemList& items)
{
  // The endpoints WS-Discovery listed
  std::set<SMBEndpoint> listed;
  const auto dnsCache = CServiceBroker::GetDNSNameCache();
  for (const auto& item : items)
  {
    const CURL url(item->GetPath());
    const std::string& host = url.GetHostName();
    std::string address;
    // A computer is listed by the address WS-Discovery found it at, even if the DNS cache has
    // another one for its name
    const bool computer =
        WSDiscovery::CWSDiscoveryPosix::IsInitialized() &&
        dynamic_cast<WSDiscovery::CWSDiscoveryPosix&>(CServiceBroker::GetWSDiscovery())
            .GetCached(host, address);
    if (!computer && !(dnsCache && dnsCache->GetCached(host, address)))
      address.clear();
    AddListedHost(listed, host, url.HasPort() ? url.GetPort() : SMB_DEFAULT_PORT, computer,
                  address);
  }

  for (const auto& server : SelectNewSMBServers(listed, GetZeroconfServers().GetServers()))
  {
    CURL serverUrl;
    serverUrl.SetProtocol("smb");
    serverUrl.SetHostName(server.ip);
    if (server.port != SMB_DEFAULT_PORT)
      serverUrl.SetPort(server.port);

    const auto item = std::make_shared<CFileItem>(server.name);
    item->SetPath(serverUrl.Get());
    item->SetFolder(true);
    items.Add(item);
  }
}
#endif

} // Unnamed namespace

CSMBDirectory::CSMBDirectory(void) = default;

CSMBDirectory::~CSMBDirectory(void) = default;

bool CSMBDirectory::GetDirectory(const CURL& url, CFileItemList& items)
{
  // We accept smb://[[[domain;]user[:password@]]server[/share[/path[/file]]]]

  // if url provided does not having anything except smb protocol, list the smb servers
  // found with WS-Discovery and mDNS to mimic smbv1 behaviour
  std::string strRoot = url.Get();
  if (strRoot == "smb://")
  {
    bool listed = false;
    if (CanDiscoverServers())
    {
      WSDiscovery::CWSDiscoveryPosix& WSInstance =
          dynamic_cast<WSDiscovery::CWSDiscoveryPosix&>(CServiceBroker::GetWSDiscovery());
      listed = WSInstance.GetServerList(items);
    }

#if defined(HAS_ZEROCONF)
    AddZeroconfServers(items);
    listed = true;
#endif

    return listed;
  }

  // the directory is read and closed on the context it was opened on
  const CSmbContextLease context = smb.GetContext(url);
  if (!context)
    return false;

  std::string strAuth;
  SMBCFILE* dir = OpenDir(*context, url, strAuth);
  if (!dir)
    return false;

  bool listed = true;
  std::vector<CFileItemPtr> fileItems;
  int closeResult = 0;
  int closeErrno = 0;
  smb.Call(
      *context,
      [&](SMBCCTX* c)
      {
        const libsmb_file_info* fi;
        struct stat st;
        while ((fi = smbc_getFunctionReaddirPlus2(c)(c, dir, &st)))
        {
          // We use UTF-8 internally, as does SMB
          std::string name = fi->name;

          if (name == "." || name == ".." || name == "lost+found")
            continue;

          URIUtils::AddSlashAtEnd(strRoot);
          std::string path = strRoot + name;

          int64_t size = 0;
          const bool isDir = S_ISDIR(st.st_mode);
          bool hidden = name.starts_with('.');

          // only stat files that can give proper responses
          if (S_ISREG(st.st_mode) || isDir)
          {
            // This is also present in stuct stat using S_IXOTH but given
            // the potential for confusion, let's be explicit.
            hidden = hidden || (fi->attrs & SMBC_DOS_MODE_HIDDEN);

            size = st.st_size;
          }

          if (isDir)
            URIUtils::AddSlashAtEnd(path);

          const auto& item = fileItems.emplace_back(std::make_shared<CFileItem>(name));
          item->SetPath(path);
          item->SetDateTime(GetDirEntryTime(st));
          item->SetFolder(isDir);
          if (!isDir)
            item->SetSize(size);

          // raw values; the DateTime above is local-time converted
          item->SetProperty(DIR_PROPERTY_STAT_MTIME, static_cast<int64_t>(st.st_mtime));
          item->SetProperty(DIR_PROPERTY_STAT_CTIME, static_cast<int64_t>(st.st_ctime));
          if (hidden)
            item->SetProperty("file:hidden", true);
        }

        // No results from readdirplus2 suggests server or share browsing.
        // Use smbclient's legacy API for this.
        if (fileItems.empty())
        {
          if (smbc_getFunctionLseekdir(c)(c, dir, 0) < 0)
          {
            const int seekErrno = errno;
            CLog::LogF(LOGERROR, "Unable to seek directory : '{}'\nunix_err:'{:x}' error: '{}'",
                       CURL::GetRedacted(strAuth), seekErrno, strerror(seekErrno));
            listed = false;
          }
          else
          {
            struct smbc_dirent* dirent;
            while ((dirent = smbc_getFunctionReaddir(c)(c, dir)))
            {
              if (dirent->smbc_type != SMBC_FILE_SHARE && dirent->smbc_type != SMBC_SERVER)
                continue;

              // Skip hidden and Windows administrative shares (names ending with '$').
              // These shares (C$, ADMIN$, IPC$, etc.) are not intended for browsing
              // and are usually inaccessible.  Filtering them here keeps the listing clean.
              const std::string shareName = dirent->name;
              if (dirent->smbc_type == SMBC_FILE_SHARE && !shareName.empty() &&
                  shareName.back() == '$')
                continue;

              std::string path(strRoot);

              // needed for network / workgroup browsing
              // skip if root if we are given a server
              if (dirent->smbc_type == SMBC_SERVER)
              {
                /* create url with same options, user, pass.. but no filename or host*/
                CURL rooturl(strRoot);
                rooturl.SetFileName("");
                rooturl.SetHostName("");
                path = smb.URLEncode(rooturl);
              }
              path = URIUtils::AddFileToFolder(path, dirent->name);
              URIUtils::AddSlashAtEnd(path);

              const auto& item = fileItems.emplace_back(std::make_shared<CFileItem>(dirent->name));
              item->SetPath(path);
              item->SetFolder(true);
            }
          }
        }

        closeResult = smbc_getFunctionClosedir(c)(c, dir);
        closeErrno = errno;
      });
  if (!listed)
    return false;
  items.AddItems(std::move(fileItems));

  if (closeResult < 0)
  {
    CLog::LogF(LOGERROR, "Unable to close directory : '{}'\nunix_err:'{:x}' error: '{}'",
               CURL::GetRedacted(strAuth), closeErrno, strerror(closeErrno));
    return true; // we already got our listing
  }

  return true;
}

/// \brief Checks authentication against SAMBA share and prompts for username and password if needed
/// \param context the context to open it on
/// \param strAuth The SMB style path
/// \return the open directory, on the context, or null
SMBCFILE* CSMBDirectory::OpenDir(CSmbContext& context, const CURL& url, std::string& strAuth)
{
  SMBCFILE* dir = nullptr;
  bool guest = false;

  /* make a writeable copy */
  CURL urlIn = CSMB::GetResolvedUrl(url);

  CPasswordManager::GetInstance().AuthenticateURL(urlIn);

  // set the username to "guest" when not provided username
  // which is required for passwordless or everyone access
  if (urlIn.GetUserName().empty())
  {
    urlIn.SetUserName("guest");
    urlIn.SetPassword(" ");
    guest = true;
  }

  strAuth = smb.URLEncode(urlIn);

  // remove the / or \ at the end. the samba library does not strip them off
  // don't do this for smb:// !!
  std::string s = strAuth;
  int len = s.length();
  if (len > 1 && s.at(len - 2) != '/' && (s.at(len - 1) == '/' || s.at(len - 1) == '\\'))
  {
    s.erase(len - 1, 1);
  }

  CLog::LogFC(LOGDEBUG, LOGSAMBA, "Using authentication url {}", CURL::GetRedacted(s));

  smb.Call(context, [&](SMBCCTX* c) { dir = smbc_getFunctionOpendir(c)(c, s.c_str()); });
  const int openErrno = errno;

  while (!dir) /* only to avoid goto in following code */
  {
    std::string cError;

    // smbc_opendir() reports failing to parse its arguments as EINVAL + 8192 + n
    const bool invalid = openErrno == EINVAL || openErrno >= EINVAL + 8192;
    if (openErrno == EACCES || openErrno == EPERM || openErrno == EAGAIN || invalid)
    {
      if (m_flags & DIR_FLAG_ALLOW_PROMPT)
      {
        if (guest) // clean user/pass if tried guest access and failed
        {
          urlIn.SetUserName("");
          urlIn.SetPassword("");
        }
        RequireAuthentication(urlIn);
      }
      break;
    }

    if (openErrno == ENODEV || openErrno == ENOENT)
      cError = fmt::format(
          fmt::runtime(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(770)),
          openErrno);
    else
      cError = strerror(openErrno);

    if (m_flags & DIR_FLAG_ALLOW_PROMPT)
      SetErrorDialog(257, cError.c_str());
    break;
  }

  if (!dir)
  {
    // write error to logfile
    CLog::LogF(LOGERROR, "Unable to open directory : '{}'\nunix_err:'{:x}' error : '{}'",
               CURL::GetRedacted(strAuth), openErrno, strerror(openErrno));
  }

  return dir;
}

bool CSMBDirectory::Create(const CURL& url2)
{
  CURL url = CSMB::GetResolvedUrl(url2);
  CPasswordManager::GetInstance().AuthenticateURL(url);
  std::string strFileName = smb.URLEncode(url);

  const CSmbContextLease context = smb.GetContext(url2);
  if (!context)
    return false;
  int result = -1;
  smb.Call(*context,
           [&](SMBCCTX* c) { result = smbc_getFunctionMkdir(c)(c, strFileName.c_str(), 0); });
  bool success = (result == 0 || EEXIST == errno);
  if (!success)
    CLog::LogF(LOGERROR, "Error( {} )", strerror(errno));

  return success;
}

bool CSMBDirectory::Remove(const CURL& url2)
{
  CURL url = CSMB::GetResolvedUrl(url2);
  CPasswordManager::GetInstance().AuthenticateURL(url);
  std::string strFileName = smb.URLEncode(url);

  const CSmbContextLease context = smb.GetContext(url2);
  if (!context)
    return false;
  int result = -1;
  smb.Call(*context,
           [&](SMBCCTX* c) { result = smbc_getFunctionRmdir(c)(c, strFileName.c_str()); });

  if (result != 0 && errno != ENOENT)
  {
    CLog::LogF(LOGERROR, "Error( {} )", strerror(errno));
    return false;
  }

  return true;
}

bool CSMBDirectory::Exists(const CURL& url2)
{
  const CSmbContextLease context = smb.GetContext(url2);
  if (!context)
    return false;

  // A bare server URL (smb://server/) has no share to stat, so smbc_stat() fails on it
  // even when the server is up. Count the server as existing if it can list its shares,
  // as it does when browsing.
  if (!url2.GetHostName().empty() && url2.GetFileName().empty())
  {
    std::string strAuth;
    SMBCFILE* const dir = OpenDir(*context, url2, strAuth);
    if (!dir)
      return false;

    smb.Call(*context, [&](SMBCCTX* c) { smbc_getFunctionClosedir(c)(c, dir); });
    return true;
  }

  CURL url = CSMB::GetResolvedUrl(url2);
  CPasswordManager::GetInstance().AuthenticateURL(url);
  std::string strFileName = smb.URLEncode(url);

  struct stat info;
  int result = -1;
  smb.Call(*context,
           [&](SMBCCTX* c) { result = smbc_getFunctionStat(c)(c, strFileName.c_str(), &info); });
  if (result != 0)
    return false;

  return S_ISDIR(info.st_mode);
}

IDirectory* XFILE::CreateSMBDirectory()
{
  return new CSMBDirectory();
}
