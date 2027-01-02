/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkWin10.h"

#include "filesystem/SpecialProtocol.h"
#include "network/NetworkUtils.h"
#include "settings/Settings.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/win10/AsyncHelpers.h"
#include "platform/win32/WIN32Util.h"
#include "platform/win32/network/AdapterAddresses.h"

#include <errno.h>
#include <mutex>
#include <string.h>

#include <Ipexport.h>
#include <Ws2tcpip.h>
#include <iphlpapi.h>
#include <ppltasks.h>
#include <ws2ipdef.h>
#ifndef IP_STATUS_BASE

// --- c&p from Ipexport.h ----------------
typedef ULONG IPAddr;       // An IP address.

typedef struct ip_option_information {
  UCHAR   Ttl;                // Time To Live
  UCHAR   Tos;                // Type Of Service
  UCHAR   Flags;              // IP header flags
  UCHAR   OptionsSize;        // Size in bytes of options data
  _Field_size_bytes_(OptionsSize)
    PUCHAR  OptionsData;        // Pointer to options data
} IP_OPTION_INFORMATION, *PIP_OPTION_INFORMATION;

typedef struct icmp_echo_reply {
  IPAddr  Address;            // Replying address
  ULONG   Status;             // Reply IP_STATUS
  ULONG   RoundTripTime;      // RTT in milliseconds
  USHORT  DataSize;           // Reply data size in bytes
  USHORT  Reserved;           // Reserved for system use
  _Field_size_bytes_(DataSize)
    PVOID   Data;               // Pointer to the reply data
  struct ip_option_information Options; // Reply options
} ICMP_ECHO_REPLY, *PICMP_ECHO_REPLY;

#define IP_STATUS_BASE              11000
#define IP_SUCCESS                  0
#define IP_REQ_TIMED_OUT            (IP_STATUS_BASE + 10)

#endif //! IP_STATUS_BASE
#include <Icmpapi.h>
#include <winrt/Windows.Networking.Connectivity.h>

using namespace winrt::Windows::Networking::Connectivity;
using namespace KODI;

CNetworkWin10::CNetworkWin10() : CNetworkBase()
{
  queryInterfaceList();

  m_statusListener->network = this;
  m_statusToken = NetworkInformation::NetworkStatusChanged(
      [listener = m_statusListener](auto&&)
      {
        std::unique_lock lock(listener->mutex);
        if (listener->network)
          listener->network->queryInterfaceList();
      });
}

CNetworkWin10::~CNetworkWin10(void)
{
  NetworkInformation::NetworkStatusChanged(m_statusToken);

  // Waits for a handler that is already running.
  std::unique_lock lock(m_statusListener->mutex);
  m_statusListener->network = nullptr;
}

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkWin10>();
}

// NetworkStatusChanged can come before an address is added, e.g. the global IPv6 address of an
// interface that was just connected. The address, interface and route change notifications are only
// declared in netioapi.h for desktop apps, so requery at most every 5 s as well.
void CNetworkWin10::UpdateInterfaces()
{
  std::unique_lock lock(m_queryMutex);
  if (m_refreshTimer.GetElapsedSeconds() >= 5.0f)
    queryInterfaceListLocked();
}

void CNetworkWin10::queryInterfaceList()
{
  std::unique_lock lock(m_queryMutex);
  queryInterfaceListLocked();
}

void CNetworkWin10::queryInterfaceListLocked()
{
  m_refreshTimer.StartZero();
  GetInterfaces().SetInterfaces(PLATFORM::WINDOWS::GetAdapterInterfaces());
}

std::vector<std::string> CNetworkWin10::GetNameServers(void)
{
  std::vector<std::string> result;

  ULONG ulOutBufLen;
  if (GetNetworkParams(nullptr, &ulOutBufLen) != ERROR_BUFFER_OVERFLOW)
    return result;

  std::vector<uint8_t> buffer(ulOutBufLen);
  PFIXED_INFO pInfo = reinterpret_cast<PFIXED_INFO>(buffer.data());

  if (GetNetworkParams(pInfo, &ulOutBufLen) == ERROR_SUCCESS)
  {
    PIP_ADDR_STRING addr = &pInfo->DnsServerList;
    while (addr)
    {
      std::string strIp = addr->IpAddress.String;
      if (!strIp.empty())
        result.push_back(strIp);

      addr = addr->Next;
    }
  }

  return result;
}

bool CNetworkWin10::IcmpPing(unsigned long host, const std::chrono::milliseconds timeout)
{
  char SendData[] = "poke";
  HANDLE hIcmpFile = IcmpCreateFile();
  BYTE ReplyBuffer[sizeof(ICMP_ECHO_REPLY) + sizeof(SendData)];

  SetLastError(ERROR_SUCCESS);

  DWORD dwRetVal =
      IcmpSendEcho2(hIcmpFile, nullptr, nullptr, nullptr, host, SendData, sizeof(SendData), nullptr,
                    ReplyBuffer, sizeof(ReplyBuffer), static_cast<DWORD>(timeout.count()));

  DWORD lastErr = GetLastError();
  if (lastErr != ERROR_SUCCESS && lastErr != IP_REQ_TIMED_OUT)
    CLog::LogF(LOGERROR, "IcmpSendEcho2 failed - {}", CWIN32Util::WUSysMsg(lastErr));

  IcmpCloseHandle(hIcmpFile);

  if (dwRetVal != 0)
  {
    PICMP_ECHO_REPLY pEchoReply = (PICMP_ECHO_REPLY)ReplyBuffer;
    return (pEchoReply->Status == IP_SUCCESS);
  }
  return false;
}
