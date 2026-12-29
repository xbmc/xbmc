/*
 *  Copyright (C) 2015-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#if defined(TARGET_WINDOWS)
#include <windows.h>
#include <winsock2.h>
#else
#include <netinet/in.h>
#endif

#include "PasswordManager.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/CurlFile.h"
#include "filesystem/DAVDirectory.h"
#include "filesystem/DAVFile.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "interfaces/json-rpc/JSONRPC.h"
#include "network/DNSNameCache.h"
#include "network/WebServer.h"
#include "network/httprequesthandler/HTTPJsonRpcHandler.h"
#include "network/httprequesthandler/HTTPVfsHandler.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"

#include <atomic>
#include <cstring>
#include <errno.h>
#include <memory>
#include <stdlib.h>
#include <string_view>

#include <gtest/gtest.h>
#include <microhttpd.h>

using namespace XFILE;
using KODI::MEDIA::MediaSection;

#define WEBSERVER_HOST          "127.0.0.1"

#define TEST_URL_JSONRPC        "jsonrpc"

#define TEST_FILES_DATA         "test"
#define TEST_FILES_DATA_RANGES  "range1;range2;range3"
#define TEST_FILES_HTML         TEST_FILES_DATA ".html"
#define TEST_FILES_RANGES       TEST_FILES_DATA "-ranges.txt"

class TestWebServer : public testing::Test
{
protected:
  TestWebServer() : sourcePath(XBMC_REF_FILE_PATH("xbmc/network/test/data/webserver/")) {}
  ~TestWebServer() override = default;

protected:
  //! CWebServer's constructor needs the service broker's logger, which does not exist
  //! during static initialisation.
  static void StartSuiteServer(std::string_view username, std::string_view password)
  {
    s_webserver = std::make_unique<CWebServer>();
    s_jsonRpcHandler = std::make_unique<CHTTPJsonRpcHandler>();
    s_vfsHandler = std::make_unique<CHTTPVfsHandler>();

    ASSERT_TRUE(s_webserver->Start(0, std::string{username}, std::string{password}));
    s_baseUrl = StringUtils::Format("http://" WEBSERVER_HOST ":{}", s_webserver->GetPort());

    s_webserver->RegisterRequestHandler(s_jsonRpcHandler.get());
    s_webserver->RegisterRequestHandler(s_vfsHandler.get());
  }

  static void StopSuiteServer()
  {
    if (s_webserver->IsStarted())
      s_webserver->Stop();

    s_webserver->UnregisterRequestHandler(s_vfsHandler.get());
    s_webserver->UnregisterRequestHandler(s_jsonRpcHandler.get());

    s_vfsHandler.reset();
    s_jsonRpcHandler.reset();
    s_webserver.reset();
    s_baseUrl.clear();
  }

  static void SetUpTestSuite() { StartSuiteServer(SERVER_USERNAME, SERVER_PASSWORD); }

  static void TearDownTestSuite() { StopSuiteServer(); }

  void SetUp() override
  {
    CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());

    SetupMediaSources();
  }

  // Credentials this suite's server requires. Empty means no authentication.
  static constexpr std::string_view SERVER_USERNAME{""};
  static constexpr std::string_view SERVER_PASSWORD{""};

  void TearDown() override
  {
    TearDownMediaSources();

    CServiceBroker::UnregisterDNSNameCache();
  }

  void SetupMediaSources()
  {
    CMediaSource source;
    source.strName = "WebServer Share";
    source.strPath = sourcePath;
    source.vecPaths.push_back(sourcePath);
    source.m_allowSharing = true;
    source.m_iDriveType = SourceType::LOCAL;
    source.GetLockInfo().SetMode(LockMode::EVERYONE);
    source.m_ignore = true;

    CMediaSourceSettings::GetInstance().AddShare(MediaSection::VIDEO, source);
  }

  void TearDownMediaSources()
  {
    CMediaSourceSettings::GetInstance().Clear();
  }

  std::string GetUrl(const std::string& path)
  {
    if (path.empty())
      return s_baseUrl;

    return URIUtils::AddFileToFolder(s_baseUrl, path);
  }

  std::string GetUrlOfTestFile(const std::string& testFile)
  {
    if (testFile.empty())
      return "";

    std::string path = URIUtils::AddFileToFolder(sourcePath, testFile);
    path = CURL::Encode(path);
    path = URIUtils::AddFileToFolder("vfs", path);

    return GetUrl(path);
  }

  bool GetLastModifiedOfTestFile(const std::string& testFile, CDateTime& lastModified)
  {
    CFile file;
    if (!file.Open(URIUtils::AddFileToFolder(sourcePath, testFile), READ_NO_CACHE))
      return false;

    struct __stat64 statBuffer;
    if (file.Stat(&statBuffer) != 0)
      return false;

    struct tm *time;
#ifdef HAVE_LOCALTIME_R
    struct tm result = {};
    time = localtime_r((time_t*)&statBuffer.st_mtime, &result);
#else
    time = localtime((time_t *)&statBuffer.st_mtime);
#endif
    if (time == NULL)
      return false;

    lastModified = *time;
    return lastModified.IsValid();
  }

  void CheckHtmlTestFileResponse(const CCurlFile& curl)
  {
    // get the HTTP header details
    const CHttpHeader& httpHeader = curl.GetHttpHeader();

    // Content-Type must be "text/html"
    EXPECT_STREQ("text/html", httpHeader.GetMimeType().c_str());
    // Must be only one "Content-Length" header
    ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
    // Content-Length must be "4"
    EXPECT_STREQ("4", httpHeader.GetValue(MHD_HTTP_HEADER_CONTENT_LENGTH).c_str());
    // Accept-Ranges must be "bytes"
    EXPECT_STREQ("bytes", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

    // check Last-Modified
    CDateTime lastModified;
    ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_HTML, lastModified));
    ASSERT_STREQ(lastModified.GetAsRFC1123DateTime().c_str(), httpHeader.GetValue(MHD_HTTP_HEADER_LAST_MODIFIED).c_str());

    // Cache-Control must contain "mag-age=0" and "no-cache"
    std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
    EXPECT_TRUE(cacheControl.find("max-age=0") != std::string::npos);
    EXPECT_TRUE(cacheControl.find("no-cache") != std::string::npos);
  }

  void CheckRangesTestFileResponse(const CCurlFile& curl, int httpStatus = MHD_HTTP_OK, bool empty = false)
  {
    // get the HTTP header details
    const CHttpHeader& httpHeader = curl.GetHttpHeader();

    // Only zero or one "Content-Length" headers
    ASSERT_GE(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());

    // check the protocol line for the expected HTTP status
    std::string httpStatusString = StringUtils::Format(" {} ", httpStatus);
    const std::string& protocolLine = httpHeader.GetProtoLine();
    ASSERT_TRUE(protocolLine.find(httpStatusString) != std::string::npos);

    // Content-Type must be "text/html"
    EXPECT_STREQ("text/plain", httpHeader.GetMimeType().c_str());
    // check Content-Length
    if (!empty)
    {
      ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
      EXPECT_STREQ("20", httpHeader.GetValue(MHD_HTTP_HEADER_CONTENT_LENGTH).c_str());
    }
    // Accept-Ranges must be "bytes"
    EXPECT_STREQ("bytes", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

    // check Last-Modified
    CDateTime lastModified;
    ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
    ASSERT_STREQ(lastModified.GetAsRFC1123DateTime().c_str(), httpHeader.GetValue(MHD_HTTP_HEADER_LAST_MODIFIED).c_str());

    // Cache-Control must contain "mag-age=0" and "no-cache"
    std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
    EXPECT_TRUE(cacheControl.find("max-age=31536000") != std::string::npos);
    EXPECT_TRUE(cacheControl.find("public") != std::string::npos);
  }

  void CheckRangesTestFileResponse(const CCurlFile& curl, const std::string& result, const CHttpRanges& ranges)
  {
    // get the HTTP header details
    const CHttpHeader& httpHeader = curl.GetHttpHeader();

    // Only zero or one "Content-Length" headers
    ASSERT_GE(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());

    // check the protocol line for the expected HTTP status
    std::string httpStatusString = StringUtils::Format(" {} ", MHD_HTTP_PARTIAL_CONTENT);
    const std::string& protocolLine = httpHeader.GetProtoLine();
    ASSERT_TRUE(protocolLine.find(httpStatusString) != std::string::npos);

    // Accept-Ranges must be "bytes"
    EXPECT_STREQ("bytes", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

    // check Last-Modified
    CDateTime lastModified;
    ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
    ASSERT_STREQ(lastModified.GetAsRFC1123DateTime().c_str(), httpHeader.GetValue(MHD_HTTP_HEADER_LAST_MODIFIED).c_str());

    // Cache-Control must contain "mag-age=0" and "no-cache"
    std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
    EXPECT_TRUE(cacheControl.find("max-age=31536000") != std::string::npos);
    EXPECT_TRUE(cacheControl.find("public") != std::string::npos);

    // If there's no range Content-Length must be "20"
    if (ranges.IsEmpty())
    {
      ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
      EXPECT_STREQ("20", httpHeader.GetValue(MHD_HTTP_HEADER_CONTENT_LENGTH).c_str());
      EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
      return;
    }

    // check Content-Range
    uint64_t firstPosition, lastPosition;
    ASSERT_TRUE(ranges.GetFirstPosition(firstPosition));
    ASSERT_TRUE(ranges.GetLastPosition(lastPosition));
    EXPECT_STREQ(HttpRangeUtils::GenerateContentRangeHeaderValue(firstPosition, lastPosition, 20).c_str(), httpHeader.GetValue(MHD_HTTP_HEADER_CONTENT_RANGE).c_str());

    std::string expectedContent = TEST_FILES_DATA_RANGES;
    const std::string expectedContentType = "text/plain";
    if (ranges.Size() == 1)
    {
      // Content-Type must be "text/html"
      EXPECT_STREQ(expectedContentType.c_str(), httpHeader.GetMimeType().c_str());

      // check the content
      CHttpRange firstRange;
      ASSERT_TRUE(ranges.GetFirst(firstRange));
      expectedContent = expectedContent.substr(static_cast<size_t>(firstRange.GetFirstPosition()), static_cast<size_t>(firstRange.GetLength()));
      EXPECT_STREQ(expectedContent.c_str(), result.c_str());

      // and Content-Length
      ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
      EXPECT_STREQ(std::to_string(static_cast<unsigned int>(expectedContent.size())).c_str(),
                   httpHeader.GetValue(MHD_HTTP_HEADER_CONTENT_LENGTH).c_str());

      return;
    }

    // Content-Type contains the multipart boundary
    const std::string expectedMimeType = "multipart/byteranges";
    std::string mimeType = httpHeader.GetMimeType();
    ASSERT_STREQ(expectedMimeType.c_str(), mimeType.c_str());

    std::string contentType = httpHeader.GetValue(MHD_HTTP_HEADER_CONTENT_TYPE);
    std::string contentTypeStart = expectedMimeType + "; boundary=";
    // it must start with "multipart/byteranges; boundary=" followed by the boundary
    ASSERT_EQ(0U, contentType.find(contentTypeStart));
    ASSERT_GT(contentType.size(), contentTypeStart.size());
    // extract the boundary
    std::string multipartBoundary = contentType.substr(contentTypeStart.size());
    ASSERT_FALSE(multipartBoundary.empty());
    multipartBoundary = "--" + multipartBoundary;

    ASSERT_EQ(0U, result.find(multipartBoundary));
    std::vector<std::string> rangeParts = StringUtils::Split(result, multipartBoundary);
    // the first part is not really a part and is therefore empty (the place before the first boundary)
    ASSERT_TRUE(rangeParts.front().empty());
    rangeParts.erase(rangeParts.begin());
    // the last part is the end of the end multipart boundary
    ASSERT_STREQ("--", rangeParts.back().c_str());
    rangeParts.erase(rangeParts.begin() + rangeParts.size() - 1);
    ASSERT_EQ(ranges.Size(), rangeParts.size());

    for (size_t i = 0; i < rangeParts.size(); ++i)
    {
      std::string data = rangeParts.at(i);
      StringUtils::Trim(data, " \r\n");

      // find the separator between header and data
      size_t pos = data.find("\r\n\r\n");
      ASSERT_NE(std::string::npos, pos);

      std::string header = data.substr(0, pos + 4);
      data = data.substr(pos + 4);

      // get the expected range
      CHttpRange range;
      ASSERT_TRUE(ranges.Get(i, range));

      // parse the header of the range part
      CHttpHeader rangeHeader;
      rangeHeader.Parse(header);

      // check Content-Type
      EXPECT_STREQ(expectedContentType.c_str(), rangeHeader.GetMimeType().c_str());

      // parse and check Content-Range
      std::string contentRangeHeader = rangeHeader.GetValue(MHD_HTTP_HEADER_CONTENT_RANGE);
      std::vector<std::string> contentRangeHeaderParts = StringUtils::Split(contentRangeHeader, "/");
      ASSERT_EQ(2U, contentRangeHeaderParts.size());

      // check the length of the range
      EXPECT_TRUE(StringUtils::IsNaturalNumber(contentRangeHeaderParts.back()));
      uint64_t contentRangeLength = str2uint64(contentRangeHeaderParts.back());
      EXPECT_EQ(range.GetLength(), contentRangeLength);

      // remove the leading "bytes " string from the range definition
      std::string contentRangeDefinition = contentRangeHeaderParts.front();
      ASSERT_EQ(0U, contentRangeDefinition.find("bytes "));
      contentRangeDefinition = contentRangeDefinition.substr(6);

      // check the start and end positions of the range
      std::vector<std::string> contentRangeParts = StringUtils::Split(contentRangeDefinition, "-");
      ASSERT_EQ(2U, contentRangeParts.size());
      EXPECT_TRUE(StringUtils::IsNaturalNumber(contentRangeParts.front()));
      uint64_t contentRangeStart = str2uint64(contentRangeParts.front());
      EXPECT_EQ(range.GetFirstPosition(), contentRangeStart);
      EXPECT_TRUE(StringUtils::IsNaturalNumber(contentRangeParts.back()));
      uint64_t contentRangeEnd = str2uint64(contentRangeParts.back());
      EXPECT_EQ(range.GetLastPosition(), contentRangeEnd);

      // make sure the length of the content matches the one of the expected range
      EXPECT_EQ(range.GetLength(), data.size());
      EXPECT_STREQ(expectedContent.substr(static_cast<size_t>(range.GetFirstPosition()), static_cast<size_t>(range.GetLength())).c_str(), data.c_str());
    }
  }

  std::string GenerateRangeHeaderValue(unsigned int start, unsigned int end)
  {
    return StringUtils::Format("bytes={}-{}", start, end);
  }

  //! \brief Files.PrepareDownload for a test file over HTTP POST, with an optional
  //!        X-Forwarded-Proto header.
  CVariant PrepareDownloadOfTestFile(const std::string& testFile,
                                     const std::string& forwardedProtocol = "")
  {
    CVariant request(CVariant::VariantTypeObject);
    request["jsonrpc"] = "2.0";
    request["id"] = 1;
    request["method"] = "Files.PrepareDownload";
    request["params"]["path"] = URIUtils::AddFileToFolder(sourcePath, testFile);

    std::string requestData;
    if (!CJSONVariantWriter::Write(request, requestData, true))
      return CVariant();

    CCurlFile curl;
    curl.SetMimeType("application/json");
    if (!forwardedProtocol.empty())
      curl.SetRequestHeader("X-Forwarded-Proto", forwardedProtocol);

    std::string response;
    if (!curl.Post(GetUrl(TEST_URL_JSONRPC), requestData, response))
      return CVariant();

    CVariant responseObj;
    if (!CJSONVariantParser::Parse(response, responseObj) || !responseObj.isObject())
      return CVariant();

    return responseObj["result"];
  }

  static std::unique_ptr<CWebServer> s_webserver;
  static std::unique_ptr<CHTTPJsonRpcHandler> s_jsonRpcHandler;
  static std::unique_ptr<CHTTPVfsHandler> s_vfsHandler;
  static std::string s_baseUrl;
  std::string sourcePath;
};

std::unique_ptr<CWebServer> TestWebServer::s_webserver;
std::unique_ptr<CHTTPJsonRpcHandler> TestWebServer::s_jsonRpcHandler;
std::unique_ptr<CHTTPVfsHandler> TestWebServer::s_vfsHandler;
std::string TestWebServer::s_baseUrl;

TEST(TestWebServerLifecycle, IsStarted)
{
  CWebServer server;
  EXPECT_FALSE(server.IsStarted());

  ASSERT_TRUE(server.Start(0, "", ""));
  EXPECT_TRUE(server.IsStarted());

  server.Stop();
  EXPECT_FALSE(server.IsStarted());
}

TEST(TestWebServerLifecycle, ReportsThePortAssignedByTheOperatingSystem)
{
  CWebServer server;
  ASSERT_TRUE(server.Start(0, "", ""));

  EXPECT_TRUE(server.IsStarted());
  EXPECT_NE(0, server.GetPort());

  server.Stop();
}

TEST_F(TestWebServer, TwoServersDoNotShareAPort)
{
  CWebServer other;
  ASSERT_TRUE(other.Start(0, "", ""));

  EXPECT_NE(0, other.GetPort());
  EXPECT_NE(s_webserver->GetPort(), other.GetPort());

  other.Stop();
  EXPECT_EQ(0, other.GetPort());
}

TEST_F(TestWebServer, CanGetJsonRpcApiDescriptionWithHttpGet)
{
  std::string result;
  CCurlFile curl;
  ASSERT_TRUE(curl.Get(GetUrl(TEST_URL_JSONRPC), result));
  ASSERT_FALSE(result.empty());

  // get the HTTP header details
  const CHttpHeader& httpHeader = curl.GetHttpHeader();

  // Content-Length header must be present
  ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
  // Content-Type must be "application/json"
  EXPECT_STREQ("application/json", httpHeader.GetMimeType().c_str());
  // Accept-Ranges must be "none"
  EXPECT_STREQ("none", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

  // Cache-Control must contain "mag-age=0" and "no-cache"
  std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
  EXPECT_TRUE(cacheControl.find("max-age=0") != std::string::npos);
  EXPECT_TRUE(cacheControl.find("no-cache") != std::string::npos);
}

TEST_F(TestWebServer, CanReadDataOverJsonRpcWithHttpGet)
{
  // initialized JSON-RPC
  JSONRPC::CJSONRPC::Initialize();

  std::string result;
  CCurlFile curl;
  ASSERT_TRUE(curl.Get(GetUrl(TEST_URL_JSONRPC "?request=" + CURL::Encode("{ \"jsonrpc\": \"2.0\", \"method\": \"JSONRPC.Version\", \"id\": 1 }")), result));
  ASSERT_FALSE(result.empty());

  // parse the JSON-RPC response
  CVariant resultObj;
  ASSERT_TRUE(CJSONVariantParser::Parse(result, resultObj));
  // make sure it's an object
  ASSERT_TRUE(resultObj.isObject());

  // get the HTTP header details
  const CHttpHeader& httpHeader = curl.GetHttpHeader();

  // Content-Length header must be present
  ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
  // Content-Type must be "application/json"
  EXPECT_STREQ("application/json", httpHeader.GetMimeType().c_str());
  // Accept-Ranges must be "none"
  EXPECT_STREQ("none", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

  // Cache-Control must contain "mag-age=0" and "no-cache"
  std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
  EXPECT_TRUE(cacheControl.find("max-age=0") != std::string::npos);
  EXPECT_TRUE(cacheControl.find("no-cache") != std::string::npos);

  // uninitialize JSON-RPC
  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, CannotModifyOverJsonRpcWithHttpGet)
{
  // initialized JSON-RPC
  JSONRPC::CJSONRPC::Initialize();

  std::string result;
  CCurlFile curl;
  ASSERT_TRUE(curl.Get(GetUrl(TEST_URL_JSONRPC "?request=" + CURL::Encode("{ \"jsonrpc\": \"2.0\", \"method\": \"Input.Left\", \"id\": 1 }")), result));
  ASSERT_FALSE(result.empty());

  // parse the JSON-RPC response
  CVariant resultObj;
  ASSERT_TRUE(CJSONVariantParser::Parse(result, resultObj));
  // make sure it's an object
  ASSERT_TRUE(resultObj.isObject());
  // it must contain the "error" property with the "Bad client permission" error code
  ASSERT_TRUE(resultObj.isMember("error") && resultObj["error"].isObject());
  ASSERT_TRUE(resultObj["error"].isMember("code") && resultObj["error"]["code"].isInteger());
  ASSERT_EQ(JSONRPC::BadPermission, resultObj["error"]["code"].asInteger());

  // get the HTTP header details
  const CHttpHeader& httpHeader = curl.GetHttpHeader();

  // Content-Length header must be present
  ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
  // Content-Type must be "application/json"
  EXPECT_STREQ("application/json", httpHeader.GetMimeType().c_str());
  // Accept-Ranges must be "none"
  EXPECT_STREQ("none", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

  // Cache-Control must contain "mag-age=0" and "no-cache"
  std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
  EXPECT_TRUE(cacheControl.find("max-age=0") != std::string::npos);
  EXPECT_TRUE(cacheControl.find("no-cache") != std::string::npos);

  // uninitialize JSON-RPC
  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, CanReadDataOverJsonRpcWithHttpPost)
{
  // initialized JSON-RPC
  JSONRPC::CJSONRPC::Initialize();

  std::string result;
  CCurlFile curl;
  curl.SetMimeType("application/json");
  ASSERT_TRUE(curl.Post(GetUrl(TEST_URL_JSONRPC), "{ \"jsonrpc\": \"2.0\", \"method\": \"JSONRPC.Version\", \"id\": 1 }", result));
  ASSERT_FALSE(result.empty());

  // parse the JSON-RPC response
  CVariant resultObj;
  ASSERT_TRUE(CJSONVariantParser::Parse(result, resultObj));
  // make sure it's an object
  ASSERT_TRUE(resultObj.isObject());

  // get the HTTP header details
  const CHttpHeader& httpHeader = curl.GetHttpHeader();

  // Content-Length header must be present
  ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
  // Content-Type must be "application/json"
  EXPECT_STREQ("application/json", httpHeader.GetMimeType().c_str());
  // Accept-Ranges must be "none"
  EXPECT_STREQ("none", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

  // Cache-Control must contain "mag-age=0" and "no-cache"
  std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
  EXPECT_TRUE(cacheControl.find("max-age=0") != std::string::npos);
  EXPECT_TRUE(cacheControl.find("no-cache") != std::string::npos);

  // uninitialize JSON-RPC
  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, CanModifyOverJsonRpcWithHttpPost)
{
  // initialized JSON-RPC
  JSONRPC::CJSONRPC::Initialize();

  std::string result;
  CCurlFile curl;
  curl.SetMimeType("application/json");
  ASSERT_TRUE(curl.Post(GetUrl(TEST_URL_JSONRPC), "{ \"jsonrpc\": \"2.0\", \"method\": \"Input.Left\", \"id\": 1 }", result));
  ASSERT_FALSE(result.empty());

  // parse the JSON-RPC response
  CVariant resultObj;
  ASSERT_TRUE(CJSONVariantParser::Parse(result, resultObj));
  // make sure it's an object
  ASSERT_TRUE(resultObj.isObject());
  // it must contain the "result" property with the "OK" value
  ASSERT_TRUE(resultObj.isMember("result") && resultObj["result"].isString());
  EXPECT_STREQ("OK", resultObj["result"].asString().c_str());

  // get the HTTP header details
  const CHttpHeader& httpHeader = curl.GetHttpHeader();

  // Content-Length header must be present
  ASSERT_EQ(1U, httpHeader.GetValues(MHD_HTTP_HEADER_CONTENT_LENGTH).size());
  // Content-Type must be "application/json"
  EXPECT_STREQ("application/json", httpHeader.GetMimeType().c_str());
  // Accept-Ranges must be "none"
  EXPECT_STREQ("none", httpHeader.GetValue(MHD_HTTP_HEADER_ACCEPT_RANGES).c_str());

  // Cache-Control must contain "mag-age=0" and "no-cache"
  std::string cacheControl = httpHeader.GetValue(MHD_HTTP_HEADER_CACHE_CONTROL);
  EXPECT_TRUE(cacheControl.find("max-age=0") != std::string::npos);
  EXPECT_TRUE(cacheControl.find("no-cache") != std::string::npos);

  // uninitialize JSON-RPC
  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, PrepareDownloadReportsTheSchemeOfThePlainRequest)
{
  JSONRPC::CJSONRPC::Initialize();

  const CVariant result = PrepareDownloadOfTestFile(TEST_FILES_HTML);
  ASSERT_TRUE(result.isObject());
  EXPECT_STREQ("http", result["protocol"].asString().c_str());

  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, PrepareDownloadReportsTheSchemeForwardedByAProxy)
{
  JSONRPC::CJSONRPC::Initialize();

  const CVariant result = PrepareDownloadOfTestFile(TEST_FILES_HTML, "https");
  ASSERT_TRUE(result.isObject());
  EXPECT_STREQ("https", result["protocol"].asString().c_str());

  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, PrepareDownloadReportsTheSchemeOfTheFirstProxyInAChain)
{
  JSONRPC::CJSONRPC::Initialize();

  const CVariant result = PrepareDownloadOfTestFile(TEST_FILES_HTML, "HTTPS, http");
  ASSERT_TRUE(result.isObject());
  EXPECT_STREQ("https", result["protocol"].asString().c_str());

  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, PrepareDownloadDoesNotReportAnUnknownForwardedScheme)
{
  JSONRPC::CJSONRPC::Initialize();

  const CVariant result = PrepareDownloadOfTestFile(TEST_FILES_HTML, "javascript");
  ASSERT_TRUE(result.isObject());
  EXPECT_STREQ("http", result["protocol"].asString().c_str());

  JSONRPC::CJSONRPC::Cleanup();
}

TEST_F(TestWebServer, CanNotHeadNonExistingFile)
{
  CCurlFile curl;
  ASSERT_FALSE(curl.Exists(CURL(GetUrlOfTestFile("file_does_not_exist"))));
}

TEST_F(TestWebServer, CanHeadFile)
{
  CCurlFile curl;
  ASSERT_TRUE(curl.Exists(CURL(GetUrlOfTestFile(TEST_FILES_HTML))));

  CheckHtmlTestFileResponse(curl);
}

TEST_F(TestWebServer, CanNotGetNonExistingFile)
{
  CCurlFile curl;
  ASSERT_FALSE(curl.Exists(CURL(GetUrlOfTestFile(("file_does_not_exist")))));
}

namespace
{
class CDavProbeServer
{
public:
  explicit CDavProbeServer(unsigned int drops = 0, unsigned int status = MHD_HTTP_MULTI_STATUS)
    : m_drops(drops),
      m_status(status)
  {
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_addr = in6addr_any;
    m_daemon =
        MHD_start_daemon(MHD_USE_DUAL_STACK | MHD_USE_INTERNAL_POLLING_THREAD, 0, nullptr, nullptr,
                         &Handle, this, MHD_OPTION_SOCK_ADDR, reinterpret_cast<sockaddr*>(&address),
                         MHD_OPTION_NOTIFY_CONNECTION, &NotifyConnection, this, MHD_OPTION_END);

    if (!m_daemon)
    {
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      m_daemon =
          MHD_start_daemon(MHD_USE_INTERNAL_POLLING_THREAD, 0, nullptr, nullptr, &Handle, this,
                           MHD_OPTION_SOCK_ADDR, reinterpret_cast<sockaddr*>(&address),
                           MHD_OPTION_NOTIFY_CONNECTION, &NotifyConnection, this, MHD_OPTION_END);
    }
  }

  ~CDavProbeServer()
  {
    if (m_daemon)
      MHD_stop_daemon(m_daemon);
  }

  uint16_t Port() const
  {
    const auto* info =
        m_daemon ? MHD_get_daemon_info(m_daemon, MHD_DAEMON_INFO_BIND_PORT) : nullptr;
    return info ? info->port : 0;
  }

  CURL Url() const
  {
    // Keep DAV transfers out of the curl pool used by the 127.0.0.1 range tests.
    return CURL{StringUtils::Format("dav://localhost:{}/dav/", Port())};
  }

  unsigned int Requests() const { return m_requests; }
  unsigned int Connections() const { return m_connections; }
  bool SawExpectedProbeHeaders() const { return m_expectedProbeHeaders; }

private:
  static void NotifyConnection(void* context,
                               MHD_Connection*,
                               void**,
                               MHD_ConnectionNotificationCode code)
  {
    if (code == MHD_CONNECTION_NOTIFY_STARTED)
      ++static_cast<CDavProbeServer*>(context)->m_connections;
  }

  static MHD_RESULT Handle(void* context,
                           MHD_Connection* connection,
                           const char*,
                           const char* method,
                           const char*,
                           const char*,
                           size_t*,
                           void** request)
  {
    auto& server = *static_cast<CDavProbeServer*>(context);
    if (!*request)
    {
      *request = context;
      return MHD_YES;
    }
    const char* depth = MHD_lookup_connection_value(connection, MHD_HEADER_KIND, "Depth");
    if (std::string_view{method} != "PROPFIND" || !depth || std::string_view{depth} != "0" ||
        MHD_lookup_connection_value(connection, MHD_HEADER_KIND, MHD_HTTP_HEADER_RANGE))
      server.m_expectedProbeHeaders = false;
    if (++server.m_requests <= server.m_drops)
      return MHD_NO;

    constexpr std::string_view body =
        "<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/dav/</D:href>"
        "</D:response></D:multistatus>";
    auto* response = MHD_create_response_from_buffer(body.size(), const_cast<char*>(body.data()),
                                                     MHD_RESPMEM_PERSISTENT);
    if (!response)
      return MHD_NO;
    const auto result = MHD_queue_response(connection, server.m_status, response);
    MHD_destroy_response(response);
    return result;
  }

  MHD_Daemon* m_daemon{nullptr};
  const unsigned int m_drops;
  const unsigned int m_status;
  std::atomic<unsigned int> m_requests{0};
  std::atomic<unsigned int> m_connections{0};
  std::atomic<bool> m_expectedProbeHeaders{true};
};
} // namespace

TEST_F(TestWebServer, DavDirectoryExistsKeepsConnectionReusable)
{
  CDavProbeServer server;
  ASSERT_NE(0, server.Port());
  const CURL url = server.Url();

  CDAVDirectory dav;
  EXPECT_TRUE(dav.Exists(url));
  EXPECT_TRUE(dav.Exists(url));
  EXPECT_EQ(2u, server.Requests());
  EXPECT_EQ(1u, server.Connections());
  EXPECT_TRUE(server.SawExpectedProbeHeaders());
}

TEST_F(TestWebServer, DavDirectoryExistsRetriesEmptyReply)
{
  CDavProbeServer server{1};
  ASSERT_NE(0, server.Port());
  const CURL url = server.Url();

  EXPECT_TRUE(CDAVDirectory().Exists(url));
  EXPECT_EQ(2u, server.Requests());
  EXPECT_EQ(2u, server.Connections());
}

TEST_F(TestWebServer, DavDirectoryExistsDoesNotRetryHttpErrors)
{
  for (const unsigned int status : {MHD_HTTP_NOT_FOUND, MHD_HTTP_METHOD_NOT_ALLOWED})
  {
    SCOPED_TRACE(status);
    CDavProbeServer server{0, status};
    ASSERT_NE(0, server.Port());
    EXPECT_FALSE(CDAVDirectory().Exists(server.Url()));
    EXPECT_EQ(1u, server.Requests());
    EXPECT_TRUE(server.SawExpectedProbeHeaders());
  }
}

TEST_F(TestWebServer, DavExecuteFailsWithoutResponse)
{
  CDavProbeServer server{1};
  ASSERT_NE(0, server.Port());
  const CURL url = server.Url();

  CDAVFile dav;
  dav.SetCustomRequest("MKCOL");
  EXPECT_FALSE(dav.Execute(url));
  EXPECT_EQ(1u, server.Requests());
}

TEST_F(TestWebServer, CanGetFile)
{
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_HTML), result));
  ASSERT_STREQ(TEST_FILES_DATA, result.c_str());

  CheckHtmlTestFileResponse(curl);
}

TEST_F(TestWebServer, CanGetFileForcingNoCache)
{
  // check non-cacheable HTML with Control-Cache: no-cache
  std::string result;
  CCurlFile curl_html;
  curl_html.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl_html.SetRequestHeader(MHD_HTTP_HEADER_CACHE_CONTROL, "no-cache");
  ASSERT_TRUE(curl_html.Get(GetUrlOfTestFile(TEST_FILES_HTML), result));
  EXPECT_STREQ(TEST_FILES_DATA, result.c_str());
  CheckHtmlTestFileResponse(curl_html);

  // check cacheable text file with Control-Cache: no-cache
  result.clear();
  CCurlFile curl_txt;
  curl_txt.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl_txt.SetRequestHeader(MHD_HTTP_HEADER_CACHE_CONTROL, "no-cache");
  ASSERT_TRUE(curl_txt.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl_txt);

  // check cacheable text file with deprecated Pragma: no-cache
  result.clear();
  CCurlFile curl_txt_pragma;
  curl_txt_pragma.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl_txt_pragma.SetRequestHeader(MHD_HTTP_HEADER_PRAGMA, "no-cache");
  ASSERT_TRUE(curl_txt_pragma.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl_txt_pragma);
}

TEST_F(TestWebServer, CanGetCachedFileWithOlderIfModifiedSince)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedOlder = lastModified - CDateTimeSpan(1, 0, 0, 0);

  // get the file with an older If-Modified-Since value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_MODIFIED_SINCE, lastModifiedOlder.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl);
}

TEST_F(TestWebServer, CanGetCachedFileWithExactIfModifiedSince)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));

  // get the file with the exact If-Modified-Since value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_MODIFIED_SINCE, lastModified.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  ASSERT_TRUE(result.empty());
  CheckRangesTestFileResponse(curl, MHD_HTTP_NOT_MODIFIED, true);
}

TEST_F(TestWebServer, CanGetCachedFileWithNewerIfModifiedSince)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedNewer = lastModified + CDateTimeSpan(1, 0, 0, 0);

  // get the file with a newer If-Modified-Since value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_MODIFIED_SINCE,
                        lastModifiedNewer.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  ASSERT_TRUE(result.empty());
  CheckRangesTestFileResponse(curl, MHD_HTTP_NOT_MODIFIED, true);
}

TEST_F(TestWebServer, CanGetCachedFileWithNewerIfModifiedSinceForcingNoCache)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedNewer = lastModified + CDateTimeSpan(1, 0, 0, 0);

  // get the file with a newer If-Modified-Since value but forcing no caching
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_MODIFIED_SINCE, lastModifiedNewer.GetAsRFC1123DateTime());
  curl.SetRequestHeader(MHD_HTTP_HEADER_CACHE_CONTROL, "no-cache");
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl);
}

TEST_F(TestWebServer, CanGetCachedFileWithOlderIfUnmodifiedSince)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedOlder = lastModified - CDateTimeSpan(1, 0, 0, 0);

  // get the file with an older If-Unmodified-Since value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_UNMODIFIED_SINCE, lastModifiedOlder.GetAsRFC1123DateTime());
  ASSERT_FALSE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
}

TEST_F(TestWebServer, CanGetCachedFileWithExactIfUnmodifiedSince)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));

  // get the file with an older If-Unmodified-Since value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_UNMODIFIED_SINCE, lastModified.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl);
}

TEST_F(TestWebServer, CanGetCachedFileWithNewerIfUnmodifiedSince)
{
  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedNewer = lastModified + CDateTimeSpan(1, 0, 0, 0);

  // get the file with a newer If-Unmodified-Since value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, "");
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_UNMODIFIED_SINCE, lastModifiedNewer.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl);
}

TEST_F(TestWebServer, CanGetRangedFileRange0_)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  const std::string range = "bytes=0-";

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify the beginning of the range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRange0_End)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  const std::string range = GenerateRangeHeaderValue(0, rangedFileContent.size());

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify the whole range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRange0_2xEnd)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  const std::string range = GenerateRangeHeaderValue(0, rangedFileContent.size() * 2);

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify a larger range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRange0_First)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  std::vector<std::string> rangedContent = StringUtils::Split(TEST_FILES_DATA_RANGES, ";");
  const std::string range = GenerateRangeHeaderValue(0, rangedContent.front().size() - 1);

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify a larger range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRangeFirst_Second)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  std::vector<std::string> rangedContent = StringUtils::Split(TEST_FILES_DATA_RANGES, ";");
  const std::string range = GenerateRangeHeaderValue(rangedContent.front().size() + 1, rangedContent.front().size() + 1 + rangedContent.at(2).size() - 1);

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify a larger range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRange_Last)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  std::vector<std::string> rangedContent = StringUtils::Split(TEST_FILES_DATA_RANGES, ";");
  const std::string range =
      StringUtils::Format("bytes=-{}", static_cast<unsigned int>(rangedContent.back().size()));

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify a larger range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRangeFirstSecond)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  std::vector<std::string> rangedContent = StringUtils::Split(TEST_FILES_DATA_RANGES, ";");
  const std::string range = StringUtils::Format(
      "bytes=0-{},{}-{}", static_cast<unsigned int>(rangedContent.front().size() - 1),
      static_cast<unsigned int>(rangedContent.front().size() + 1),
      static_cast<unsigned int>(rangedContent.front().size() + 1) +
          static_cast<unsigned int>(rangedContent.at(1).size() - 1));

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify a larger range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetRangedFileRangeFirstSecondLast)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  std::vector<std::string> rangedContent = StringUtils::Split(TEST_FILES_DATA_RANGES, ";");
  const std::string range = StringUtils::Format(
      "bytes=0-{},{}-{},-{}", static_cast<unsigned int>(rangedContent.front().size() - 1),
      static_cast<unsigned int>(rangedContent.front().size() + 1),
      static_cast<unsigned int>(rangedContent.front().size() + 1) +
          static_cast<unsigned int>(rangedContent.at(1).size() - 1),
      static_cast<unsigned int>(rangedContent.back().size()));

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the whole file but specify a larger range
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetCachedRangedFileWithOlderIfRange)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  const std::string range = "bytes=0-";

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedOlder = lastModified - CDateTimeSpan(1, 0, 0, 0);

  // get the whole file (but ranged) with an older If-Range value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_RANGE, lastModifiedOlder.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  EXPECT_STREQ(TEST_FILES_DATA_RANGES, result.c_str());
  CheckRangesTestFileResponse(curl);
}

TEST_F(TestWebServer, CanGetCachedRangedFileWithExactIfRange)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  const std::string range = "bytes=0-";

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));

  // get the whole file (but ranged) with an older If-Range value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_RANGE, lastModified.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

TEST_F(TestWebServer, CanGetCachedRangedFileWithNewerIfRange)
{
  const std::string rangedFileContent = TEST_FILES_DATA_RANGES;
  const std::string range = "bytes=0-";

  CHttpRanges ranges;
  ASSERT_TRUE(ranges.Parse(range, rangedFileContent.size()));

  // get the last modified date of the file
  CDateTime lastModified;
  ASSERT_TRUE(GetLastModifiedOfTestFile(TEST_FILES_RANGES, lastModified));
  CDateTime lastModifiedNewer = lastModified + CDateTimeSpan(1, 0, 0, 0);

  // get the whole file (but ranged) with an older If-Range value
  std::string result;
  CCurlFile curl;
  curl.SetRequestHeader(MHD_HTTP_HEADER_RANGE, range);
  curl.SetRequestHeader(MHD_HTTP_HEADER_IF_RANGE, lastModifiedNewer.GetAsRFC1123DateTime());
  ASSERT_TRUE(curl.Get(GetUrlOfTestFile(TEST_FILES_RANGES), result));
  CheckRangesTestFileResponse(curl, result, ranges);
}

/*!
 \brief Web server requiring authentication, with the credentials held by the password manager
 rather than being part of the requested url.

 This is what adding a source with a username/password gives us: sources.xml holds the plain url
 and passwords.xml holds the credentials, so every request has to pick them up from
 CPasswordManager. Anything talking to the server directly instead of going through CFile has to
 apply them itself, which is what these tests cover.
 */
class TestWebServerAuth : public TestWebServer
{
protected:
  static constexpr std::string_view SERVER_USERNAME{"kodi"};
  static constexpr std::string_view SERVER_PASSWORD{"secret"};

  static void SetUpTestSuite() { StartSuiteServer(SERVER_USERNAME, SERVER_PASSWORD); }

  static void TearDownTestSuite() { StopSuiteServer(); }

  void SetUp() override
  {
    CPasswordManager::GetInstance().Clear();
    TestWebServer::SetUp();

    // remember the credentials for the server, as saving a source with a username/password does
    CURL authenticatedUrl{s_baseUrl};
    authenticatedUrl.SetUserName(std::string{SERVER_USERNAME});
    authenticatedUrl.SetPassword(std::string{SERVER_PASSWORD});
    CPasswordManager::GetInstance().SaveAuthenticatedURL(authenticatedUrl, false);
  }

  void TearDown() override
  {
    CPasswordManager::GetInstance().Clear();

    TestWebServer::TearDown();
  }
};

// The static CCurlFile helpers that talk to the server directly and so have to apply the stored
// credentials themselves. Each is invoked through a uniform bool(const CURL&) wrapper (discarding
// the header/type output and only reporting success) so the same test can cover all of them.
bool InvokeGetMimeType(const CURL& url)
{
  std::string content;
  return CCurlFile::GetMimeType(url, content);
}

bool InvokeGetContentType(const CURL& url)
{
  std::string content;
  return CCurlFile::GetContentType(url, content);
}

bool InvokeGetHttpHeader(const CURL& url)
{
  CHttpHeader headers;
  return CCurlFile::GetHttpHeader(url, headers);
}

struct AuthHelperCase
{
  const char* name;
  bool (*invoke)(const CURL& url);
  bool withCredentials;
};

class TestWebServerAuthHelper : public TestWebServerAuth,
                                public testing::WithParamInterface<AuthHelperCase>
{
};

// Every helper must succeed when the credentials are known to the password manager and fail when
// they are not (proving authentication is really being applied, not that the server lets us in).
TEST_P(TestWebServerAuthHelper, AppliesStoredCredentials)
{
  const AuthHelperCase& helper = GetParam();

  // TestWebServerAuth::SetUp() has seeded the credentials; drop them again for the negative cases
  if (!helper.withCredentials)
    CPasswordManager::GetInstance().Clear();

  // the url deliberately carries no credentials, they have to come from the password manager
  const CURL url{GetUrlOfTestFile(TEST_FILES_RANGES)};
  ASSERT_TRUE(url.GetUserName().empty());

  EXPECT_EQ(helper.withCredentials, helper.invoke(url));
}

INSTANTIATE_TEST_SUITE_P(
    Helpers,
    TestWebServerAuthHelper,
    testing::Values(AuthHelperCase{"GetMimeType_WithCredentials", InvokeGetMimeType, true},
                    AuthHelperCase{"GetMimeType_NoCredentials", InvokeGetMimeType, false},
                    AuthHelperCase{"GetContentType_WithCredentials", InvokeGetContentType, true},
                    AuthHelperCase{"GetContentType_NoCredentials", InvokeGetContentType, false},
                    AuthHelperCase{"GetHttpHeader_WithCredentials", InvokeGetHttpHeader, true},
                    AuthHelperCase{"GetHttpHeader_NoCredentials", InvokeGetHttpHeader, false}),
    [](const testing::TestParamInfo<AuthHelperCase>& info) { return info.param.name; });

TEST_F(TestWebServerAuth, GetMimeTypeReturnsTheCorrectType)
{
  // the url deliberately carries no credentials, they have to come from the password manager
  const CURL url{GetUrlOfTestFile(TEST_FILES_RANGES)};
  ASSERT_TRUE(url.GetUserName().empty());

  std::string mimeType;
  ASSERT_TRUE(CCurlFile::GetMimeType(url, mimeType));
  EXPECT_STREQ("text/plain", mimeType.c_str());
}

TEST_F(TestWebServerAuth, GetContentTypeReturnsTheCorrectType)
{
  const CURL url{GetUrlOfTestFile(TEST_FILES_RANGES)};
  ASSERT_TRUE(url.GetUserName().empty());

  std::string contentType;
  ASSERT_TRUE(CCurlFile::GetContentType(url, contentType));
  EXPECT_TRUE(contentType.find("text/plain") != std::string::npos);
}

TEST_F(TestWebServerAuth, CanStatWithStoredCredentials)
{
  // CFile::Stat() has always applied the stored credentials, unlike the CCurlFile helpers above
  struct __stat64 buffer;
  ASSERT_EQ(0, CFile::Stat(CURL{GetUrlOfTestFile(TEST_FILES_RANGES)}, &buffer));
}

//! \brief Points debug.screenshotpath somewhere no media source covers.
class TestWebServerScreenshots : public TestWebServer
{
protected:
  void SetUp() override
  {
    TestWebServer::SetUp();

    m_screenshotDir =
        URIUtils::AddFileToFolder(CSpecialProtocol::TranslatePath("special://temp/"), "shots");
    ASSERT_TRUE(CDirectory::Create(m_screenshotDir));
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
        CSettings::SETTING_DEBUG_SCREENSHOTPATH, m_screenshotDir);
  }

  void TearDown() override
  {
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
        CSettings::SETTING_DEBUG_SCREENSHOTPATH, "");
    CDirectory::RemoveRecursive(m_screenshotDir);

    TestWebServer::TearDown();
  }

  //! \brief Writes a file and answers the /vfs URL of the special:// path
  //!        GUI.TakeScreenshot would hand out for it.
  std::string WriteFile(const std::string& directory, const std::string& specialPath)
  {
    CFile file;
    EXPECT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(directory, m_name), true));
    EXPECT_EQ(static_cast<ssize_t>(std::strlen(TEST_FILES_DATA)),
              file.Write(TEST_FILES_DATA, std::strlen(TEST_FILES_DATA)));
    file.Close();

    return GetUrl(URIUtils::AddFileToFolder("vfs", CURL::Encode(specialPath)));
  }

  const std::string m_name{"screenshot00000.png"};
  std::string m_screenshotDir;
};

TEST_F(TestWebServerScreenshots, CanGetAScreenshotNoMediaSourceCovers)
{
  const std::string url = WriteFile(m_screenshotDir, "special://screenshots/" + m_name);

  CCurlFile curl;
  std::string result;
  ASSERT_TRUE(curl.Get(url, result));
  EXPECT_STREQ(TEST_FILES_DATA, result.c_str());
}

TEST_F(TestWebServerScreenshots, CannotGetAFileTheScreenshotFolderOnlyLeadsTo)
{
  // a sibling of the screenshot folder: reachable through it, and not a screenshot
  const std::string outside = CSpecialProtocol::TranslatePath("special://temp/");
  const std::string path = "special://screenshots/../" + m_name;
  const std::string url = WriteFile(outside, path);
  ASSERT_TRUE(CFile::Exists(path)) << "the guard, not the file being absent, must refuse this";

  CCurlFile curl;
  std::string result;
  EXPECT_FALSE(curl.Get(url, result));

  CFile::Delete(URIUtils::AddFileToFolder(outside, m_name));
}
