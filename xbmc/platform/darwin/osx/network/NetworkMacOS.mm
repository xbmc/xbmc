/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkMacOS.h"

#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/posix/network/bsd/KernelNetworkBsd.h"

#include <array>
#include <errno.h>

#import <Foundation/Foundation.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/route.h>
#include <netinet/if_ether.h>
#include <sys/sockio.h>
#include <unistd.h>

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkMacOS>();
}

CNetworkMacOS::CNetworkMacOS()
  : CNetworkPosix(std::make_unique<KODI::PLATFORM::POSIX::CKernelNetworkBsd>())
{
}

std::vector<std::string> CNetworkMacOS::GetNameServers()
{
  __block std::vector<std::string> result;
  @autoreleasepool
  {
    // Create an SCPreferencesRef object for the system preferences
    SCPreferencesRef preferences = SCPreferencesCreate(nullptr, CFSTR("GetDNSInfo"), nullptr);
    if (!preferences)
    {
      CLog::Log(LOGWARNING, "Unable to determine nameservers");
      return result;
    }

    // Get the current DNS configuration from system preferences
    CFDictionaryRef currentDNSConfig =
        static_cast<CFDictionaryRef>(SCPreferencesGetValue(preferences, kSCPrefNetworkServices));
    if (currentDNSConfig)
    {
      NSDictionary* networkServices = (__bridge NSDictionary*)currentDNSConfig;
      [networkServices
          enumerateKeysAndObjectsUsingBlock:^(NSString* key, NSDictionary* service, BOOL* stop) {
            NSDictionary* dnsSettings = service[static_cast<NSString*>(kSCEntNetDNS)];
            NSArray* dnsServers = dnsSettings[static_cast<NSString*>(kSCPropNetDNSServerAddresses)];
            for (NSString* dnsServer in dnsServers)
            {
              result.emplace_back(dnsServer.UTF8String);
            }
          }];
      CFRelease(preferences);
    }
  }

  if (result.empty())
  {
    CLog::Log(LOGWARNING, "Unable to determine nameservers");
  }
  return result;
}

bool CNetworkMacOS::IcmpPing(unsigned long remote_ip, const std::chrono::milliseconds timeout)
{
  char cmd_line[64];

  struct in_addr host_ip;
  host_ip.s_addr = static_cast<in_addr_t>(remote_ip);

  snprintf(cmd_line, sizeof(cmd_line), "ping -c 1 -t %d %s",
           static_cast<int>(std::chrono::ceil<std::chrono::seconds>(timeout).count()),
           inet_ntoa(host_ip));

  int status = -1;
  status = system(cmd_line);
  int result = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

  // http://linux.about.com/od/commands/l/blcmdl8_ping.htm ;
  // 0 reply
  // 1 no reply
  // else some error

  if (result < 0 || result > 1)
    CLog::Log(LOGERROR, "Ping fail : status = {}, errno = {} : '{}'", status, errno, cmd_line);

  return result == 0;
}
