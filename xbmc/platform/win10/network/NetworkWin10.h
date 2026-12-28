/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"
#include "utils/Stopwatch.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <IPTypes.h>
#include <winrt/Windows.Networking.Connectivity.h>

class CNetworkWin10 : public CNetworkBase
{
public:
    CNetworkWin10();
    virtual ~CNetworkWin10(void);

    std::vector<std::string> GetNameServers(void) override;

    bool IcmpPing(
        unsigned long host,
        const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) override;

  protected:
    void UpdateInterfaces() override;

  private:
    //! Shared with the status handler, which can still run while this object is destroyed.
    struct StatusListener
    {
      std::mutex mutex;
      CNetworkWin10* network{nullptr};
    };

    int GetSocket() { return m_sock; }
    void queryInterfaceList();
    void queryInterfaceListLocked();

    int m_sock;
    std::mutex m_queryMutex;
    CStopWatch m_refreshTimer;
    std::shared_ptr<StatusListener> m_statusListener{std::make_shared<StatusListener>()};
    winrt::event_token m_statusToken;
};

