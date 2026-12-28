/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "XBDateTime.h"
#include "filesystem/ZipManager.h"
#include "network/DNSNameCache.h"
#include "network/WebServer.h"
#include "network/httprequesthandler/HTTPFileHandler.h"
#include "test/TestUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

#include <atomic>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace
{
//! \brief Serves a zip that is replaced before its date is checked a second time
class CReplacedZipHandler : public CHTTPFileHandler
{
public:
  explicit CReplacedZipHandler(std::atomic<int>& checks) : m_checks(checks) {}
  CReplacedZipHandler(const HTTPRequest& request, std::atomic<int>& checks)
    : CHTTPFileHandler(request),
      m_checks(checks)
  {
    if (request.method == HEAD)
      ++m_checks;
    m_isReplaced = m_checks > 1;
    SetFile(m_isReplaced ? XBMC_REF_FILE_PATH("xbmc/filesystem/test/extendedlocalheader.zip")
                         : XBMC_REF_FILE_PATH("xbmc/filesystem/test/reffile.txt.zip"),
            MHD_HTTP_OK);
  }

  IHTTPRequestHandler* Create(const HTTPRequest& request) const override
  {
    return new CReplacedZipHandler(request, m_checks);
  }
  bool CanHandleRequest(const HTTPRequest& request) const override { return true; }
  bool GetLastModifiedDate(CDateTime& lastModified) const override
  {
    lastModified = CDateTime(m_isReplaced ? 2026 : 2025, 1, 1, 0, 0, 0);
    return true;
  }

private:
  std::atomic<int>& m_checks;
  bool m_isReplaced{false};
};
} // unnamed namespace

TEST(TestZipManager, ListOfZipReplacedWhileReadIsNotKept)
{
  std::atomic<int> checks{0};
  CReplacedZipHandler handler{checks};
  CWebServer webServer;
  ASSERT_TRUE(webServer.Start(0, "", ""));
  webServer.RegisterRequestHandler(&handler);
  CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());
  const CURL zip{StringUtils::Format("http://localhost:{}/file.zip", webServer.GetPort())};

  std::vector<SZipEntry> entries;
  EXPECT_TRUE(g_ZipManager.GetZipList(URIUtils::CreateArchivePath("zip", zip), entries));
  SZipEntry entry;
  EXPECT_FALSE(
      g_ZipManager.GetZipEntry(URIUtils::CreateArchivePath("zip", zip, "reffile.txt"), entry));
  EXPECT_TRUE(g_ZipManager.GetZipEntry(URIUtils::CreateArchivePath("zip", zip, "en.xml"), entry));

  CServiceBroker::UnregisterDNSNameCache();
  webServer.Stop();
  webServer.UnregisterRequestHandler(&handler);
}
