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
#include "filesystem/CurlFile.h"
#include "network/DNSNameCache.h"
#include "network/WebServer.h"
#include "network/httprequesthandler/IHTTPRequestHandler.h"
#include "utils/HttpRangeUtils.h"
#include "utils/StringUtils.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr int64_t FILE_SIZE = 4 * 1024 * 1024;
constexpr int64_t SEEK_POS = 2 * 1024 * 1024;

uint8_t PatternAt(int64_t pos)
{
  return static_cast<uint8_t>((pos * 7) % 251);
}

struct ServerState
{
  std::vector<uint8_t> data;
  std::atomic<int> refuse{0}; // number of upcoming requests to refuse
  std::atomic<int> refuseStatus{MHD_HTTP_FORBIDDEN};
  std::atomic<int> requests{0};
};

// Serves a file with ranges and refuses a given number of requests with refuseStatus, 403 by
// default like a server whose limit of connections per file is reached
class CLimitedFileHandler : public IHTTPRequestHandler
{
public:
  explicit CLimitedFileHandler(std::shared_ptr<ServerState> state) : m_state(std::move(state)) {}
  CLimitedFileHandler(const HTTPRequest& request, std::shared_ptr<ServerState> state)
    : IHTTPRequestHandler(request),
      m_state(std::move(state))
  {
  }

  IHTTPRequestHandler* Create(const HTTPRequest& request) const override
  {
    return new CLimitedFileHandler(request, m_state);
  }

  bool CanHandleRequest(const HTTPRequest& request) const override
  {
    return request.pathUrl == "/file.bin";
  }

  // CWebServer only parses the Range header of a request that can be cached
  bool CanHandleRanges() const override { return true; }
  bool CanBeCached() const override { return true; }
  bool GetLastModifiedDate(CDateTime& lastModified) const override
  {
    lastModified = CDateTime(2026, 1, 1, 0, 0, 0);
    return true;
  }

  MHD_RESULT HandleRequest() override
  {
    ++m_state->requests;
    if (m_state->refuse > 0)
    {
      --m_state->refuse;
      m_response.type = HTTPError;
      m_response.status = m_state->refuseStatus;
      return MHD_YES;
    }

    const uint64_t size = m_state->data.size();
    uint64_t first = 0;
    uint64_t last = size - 1;
    m_response.status = MHD_HTTP_OK;
    if (GetRequestedRanges(size) && !m_request.ranges.IsEmpty())
    {
      first = m_request.ranges.Begin()->GetFirstPosition();
      last = m_request.ranges.Begin()->GetLastPosition();
      m_response.status = MHD_HTTP_PARTIAL_CONTENT;
      AddResponseHeader(MHD_HTTP_HEADER_CONTENT_RANGE,
                        HttpRangeUtils::GenerateContentRangeHeaderValue(first, last, size));
    }
    m_responseRange = CHttpResponseRange(m_state->data.data() + first, first, last);
    m_response.type = HTTPMemoryDownloadNoFreeNoCopy;
    m_response.contentType = "application/octet-stream";
    m_response.totalLength = size;
    return MHD_YES;
  }

  HttpResponseRanges GetResponseData() const override { return {m_responseRange}; }

private:
  std::shared_ptr<ServerState> m_state;
  CHttpResponseRange m_responseRange;
};

} // unnamed namespace

class TestCurlFileSeek : public testing::Test
{
protected:
  void SetUp() override
  {
    m_state->data.resize(FILE_SIZE);
    for (int64_t i = 0; i < FILE_SIZE; ++i)
      m_state->data[i] = PatternAt(i);

    CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());
    ASSERT_TRUE(m_webServer.Start(0, "", ""));
    m_webServer.RegisterRequestHandler(&m_handler);
    m_url = CURL(StringUtils::Format("http://localhost:{}/file.bin", m_webServer.GetPort()));
  }

  void TearDown() override
  {
    if (m_webServer.IsStarted())
      m_webServer.Stop();
    m_webServer.UnregisterRequestHandler(&m_handler);
    CServiceBroker::UnregisterDNSNameCache();
  }

  static void ExpectDataAt(XFILE::CCurlFile& file, int64_t pos)
  {
    uint8_t buffer[4096];
    ASSERT_EQ(file.Read(buffer, sizeof(buffer)), static_cast<ssize_t>(sizeof(buffer)));
    for (size_t i = 0; i < sizeof(buffer); ++i)
      ASSERT_EQ(buffer[i], PatternAt(pos + i)) << "at offset " << pos + i;
  }

  std::shared_ptr<ServerState> m_state = std::make_shared<ServerState>();
  CLimitedFileHandler m_handler{m_state};
  CWebServer m_webServer;
  CURL m_url;
};

TEST_F(TestCurlFileSeek, RefusedReconnectFallsBackToSingleSession)
{
  XFILE::CCurlFile file;
  ASSERT_TRUE(file.Open(m_url));
  EXPECT_EQ(file.GetLength(), FILE_SIZE);

  // the additional connection of the multi session is refused
  m_state->refuse = 1;
  ASSERT_EQ(file.Seek(SEEK_POS, SEEK_SET), SEEK_POS);
  ExpectDataAt(file, SEEK_POS);
  EXPECT_EQ(m_state->requests, 3);
}

TEST_F(TestCurlFileSeek, RefusedReconnectIsRetried)
{
  XFILE::CCurlFile file;
  ASSERT_TRUE(file.Open(m_url));

  // also the first reconnect with a single session is refused
  m_state->refuse = 2;
  ASSERT_EQ(file.Seek(SEEK_POS, SEEK_SET), SEEK_POS);
  ExpectDataAt(file, SEEK_POS);
  EXPECT_EQ(m_state->requests, 4);
}

TEST_F(TestCurlFileSeek, FailedSeekIsReportedAndNextSeekReconnects)
{
  XFILE::CCurlFile file;
  ASSERT_TRUE(file.Open(m_url));

  m_state->refuse = 100;
  EXPECT_EQ(file.Seek(SEEK_POS, SEEK_SET), -1);
  EXPECT_EQ(file.GetLength(), FILE_SIZE);

  m_state->refuse = 0;
  ASSERT_EQ(file.Seek(0, SEEK_SET), 0);
  ExpectDataAt(file, 0);
}

TEST_F(TestCurlFileSeek, OtherErrorIsNotRetried)
{
  XFILE::CCurlFile file;
  ASSERT_TRUE(file.Open(m_url));

  m_state->refuse = 100;
  m_state->refuseStatus = MHD_HTTP_NOT_FOUND;
  EXPECT_EQ(file.Seek(SEEK_POS, SEEK_SET), -1);
  EXPECT_EQ(m_state->requests, 3);
}

TEST_F(TestCurlFileSeek, ErrorAtEndOfFileKeepsSeek)
{
  XFILE::CCurlFile file;
  ASSERT_TRUE(file.Open(m_url));

  m_state->refuse = 100;
  m_state->refuseStatus = 416; // Range Not Satisfiable
  EXPECT_EQ(file.Seek(FILE_SIZE, SEEK_SET), FILE_SIZE);
  EXPECT_EQ(m_state->requests, 2);
}
