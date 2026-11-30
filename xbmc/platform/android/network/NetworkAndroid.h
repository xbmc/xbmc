/*
 *  Copyright (C) 2016 Christian Browet
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include "platform/android/activity/JNIXBMCConnectivityManagerNetworkCallback.h"

#include <mutex>
#include <string>

#include <androidjni/Network.h>

class CNetworkAndroid : public CNetworkBase, public jni::CJNIXBMCConnectivityManagerNetworkCallback
{

public:
  CNetworkAndroid();
  ~CNetworkAndroid() override;

  // CNetwork interface
public:
  bool GetHostName(std::string& hostname) override;
  std::vector<std::string> GetNameServers() override;

  // Ping remote host
  bool IcmpPing(unsigned long remote_ip,
                const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) override;

protected:
  void RetrieveInterfaces();
  std::optional<KODI::NETWORK::MacAddress> LookupHostMacAddress(
      const KODI::NETWORK::CIpAddress& host) override;

public:
  void onAvailable(const CJNINetwork network) override;
  void onLost(const CJNINetwork network) override;
  void onLinkPropertiesChanged(const CJNINetwork network,
                               const CJNILinkProperties linkProperties) override;

private:
  void SetDefaultInterface(const CJNILinkProperties& linkProperties);

  // Name from the last reverse lookup, so that it is not repeated on every call
  std::mutex m_hostNameMutex;
  std::string m_hostNameAddress;
  std::string m_hostName;
};
