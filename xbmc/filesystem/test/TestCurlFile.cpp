/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "URL.h"
#include "filesystem/CurlFile.h"
#include "filesystem/DAVDirectory.h"
#include "filesystem/DAVFile.h"
#include "platform/Environment.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "PlatformDefs.h"

using namespace std::chrono_literals;

namespace
{
// A delayed body can go to a connection the client has closed
#if defined(MSG_NOSIGNAL)
constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
constexpr int SEND_FLAGS = 0;
#endif

// Restores process-wide proxy variables after a test
class CScopedEnvironment
{
public:
  ~CScopedEnvironment()
  {
    for (auto it = m_backup.rbegin(); it != m_backup.rend(); ++it)
    {
      if (it->isSet)
        CEnvironment::setenv(it->name, it->value);
      else
        CEnvironment::unsetenv(it->name);
    }
  }

  void Set(const std::string& name, const std::string& value)
  {
    const auto existing = std::find_if(m_backup.begin(), m_backup.end(),
                                       [&](const Backup& backup) { return backup.name == name; });
    if (existing == m_backup.end())
    {
      const char* oldValue = std::getenv(name.c_str());
      m_backup.push_back({name, oldValue != nullptr, oldValue != nullptr ? oldValue : ""});
    }
    CEnvironment::setenv(name, value);
  }

private:
  struct Backup
  {
    std::string name;
    bool isSet;
    std::string value;
  };

  std::vector<Backup> m_backup;
};

//! Keep-alive HTTP/1.1 server on loopback that counts connections and records requests
class CProbeServer
{
public:
  ~CProbeServer() { Stop(); }

  bool Start()
  {
    m_listener = socket(AF_INET, SOCK_STREAM, 0);
    if (m_listener == INVALID_SOCKET)
      return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(address);
    if (bind(m_listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        getsockname(m_listener, reinterpret_cast<sockaddr*>(&address), &length) != 0 ||
        listen(m_listener, 10) != 0)
      return false;
    m_port = ntohs(address.sin_port);
    m_acceptThread = std::thread([this] { AcceptLoop(); });
    return true;
  }

  void Stop()
  {
    m_stop = true;
    if (m_acceptThread.joinable())
      m_acceptThread.join();
    for (auto& thread : m_clientThreads)
      thread.join();
    m_clientThreads.clear();
    if (m_listener != INVALID_SOCKET)
      closesocket(m_listener);
    m_listener = INVALID_SOCKET;
  }

  std::string Url(const std::string& path, const std::string& protocol = "http") const
  {
    return protocol + "://127.0.0.1:" + std::to_string(m_port) + path;
  }

  int Port() const { return m_port; }
  int Connections() const { return m_connections; }

  std::vector<std::string> Requests() const
  {
    std::unique_lock lock(m_mutex);
    return m_requests;
  }

private:
  static bool WaitReadable(SOCKET socket)
  {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socket, &readable);
    timeval wait = {0, 50000};
    return select(static_cast<int>(socket) + 1, &readable, nullptr, nullptr, &wait) == 1;
  }

  static void Send(SOCKET client, const std::string& data)
  {
    send(client, data.data(), static_cast<int>(data.size()), SEND_FLAGS);
  }

  void AcceptLoop()
  {
    while (!m_stop)
    {
      if (!WaitReadable(m_listener))
        continue;
      const SOCKET client = accept(m_listener, nullptr, nullptr);
      if (client == INVALID_SOCKET)
        continue;
#if defined(SO_NOSIGPIPE)
      const int on = 1;
      setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
      ++m_connections;
      m_clientThreads.emplace_back([this, client] { Serve(client); });
    }
  }

  void Serve(SOCKET client)
  {
    std::string received;
    while (!m_stop)
    {
      const size_t end = received.find("\r\n\r\n");
      if (end == std::string::npos)
      {
        if (!WaitReadable(client))
          continue;
        char buffer[4096];
        const int read = recv(client, buffer, sizeof(buffer), 0);
        if (read <= 0)
          break;
        received.append(buffer, read);
        continue;
      }
      const std::string requestHeaders = received.substr(0, end);
      const std::string requestLine = requestHeaders.substr(0, requestHeaders.find("\r\n"));
      const bool authorized = requestHeaders.find("Authorization:") != std::string::npos;
      size_t contentLength = 0;
      for (size_t lineStart = requestHeaders.find("\r\n"); lineStart != std::string::npos;)
      {
        lineStart += 2;
        const size_t lineEnd = requestHeaders.find("\r\n", lineStart);
        const std::string_view line =
            std::string_view(requestHeaders)
                .substr(lineStart,
                        lineEnd == std::string::npos ? std::string::npos : lineEnd - lineStart);
        if (line.size() > 15 && StringUtils::StartsWithNoCase(line, "Content-Length:"))
          contentLength = std::strtoul(std::string(line.substr(15)).c_str(), nullptr, 10);
        lineStart = lineEnd;
      }
      received.erase(0, end + 4);
      while (received.size() < contentLength && !m_stop)
      {
        if (!WaitReadable(client))
          continue;
        char buffer[4096];
        const int read = recv(client, buffer, sizeof(buffer), 0);
        if (read <= 0)
          break;
        received.append(buffer, read);
      }
      received.erase(0, std::min(contentLength, received.size()));
      const size_t methodEnd = requestLine.find(' ');
      const std::string method = requestLine.substr(0, methodEnd);
      std::string target =
          requestLine.substr(methodEnd + 1, requestLine.find(' ', methodEnd + 1) - methodEnd - 1);
      const std::string ftpPrefix = "ftp://ftp.invalid";
      if (target.compare(0, ftpPrefix.size(), ftpPrefix) == 0)
        target.erase(0, ftpPrefix.size());
      {
        std::unique_lock lock(m_mutex);
        m_requests.push_back(method + " " + target);
      }
      Respond(client, method, target, authorized);
    }
    closesocket(client);
  }

  static void Respond(SOCKET client,
                      const std::string& method,
                      const std::string& target,
                      bool authorized)
  {
    std::string status = "404 Not Found";
    std::string headers;
    std::string body = "missing";
    if (method == "PROPFIND" && target == "/movies/My%20Films/")
    {
      const std::string folder = "<D:propstat><D:prop><D:resourcetype><D:collection/>"
                                 "</D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status>"
                                 "</D:propstat></D:response>";
      status = "207 Multi-Status";
      body = "<D:multistatus xmlns:D=\"DAV:\">"
             "<D:response><D:href>/movies/My%20Films/</D:href>" +
             folder + "<D:response><D:href>/movies/My%20Films/Extras/</D:href>" + folder +
             "</D:multistatus>";
    }
    else if (target == "/file" || target.starts_with("/movies/"))
    {
      status = "200 OK";
      body = "data";
    }
    else if (target == "/nohead" && method == "HEAD")
    {
      status = "405 Method Not Allowed";
      body.clear();
    }
    else if (target == "/nohead")
    {
      status = "206 Partial Content";
      headers = "Content-Range: bytes 0-1/4\r\n";
      body = "da";
    }
    else if (target == "/noheadstat" && method == "HEAD")
    {
      status = "405 Method Not Allowed";
      body.clear();
    }
    else if (target == "/noheadstat")
    {
      status = "200 OK";
      body = "data";
    }
    else if (target == "/broken")
    {
      status = "500 Internal Server Error";
      body = "error";
    }
    else if (target == "/authonly" && !authorized)
    {
      status = "401 Unauthorized";
      headers = "WWW-Authenticate: Basic realm=\"test\"\r\n";
      body = "denied";
    }
    else if (target == "/authonly" && method == "HEAD")
    {
      status = "405 Method Not Allowed";
      body.clear();
    }
    else if (target == "/authonly")
    {
      status = "200 OK";
      body = "data";
    }
    else if (target == "/private")
    {
      status = "401 Unauthorized";
      headers = "WWW-Authenticate: Basic realm=\"test\"\r\n";
      body = "denied";
    }

    Send(client, "HTTP/1.1 " + status + "\r\n" + headers +
                     "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n");
    if (method == "HEAD")
      return;
    // Some servers write an error body separately from its headers
    if (status == "404 Not Found")
      std::this_thread::sleep_for(100ms);
    Send(client, body);
  }

  SOCKET m_listener{INVALID_SOCKET};
  int m_port{0};
  std::atomic<bool> m_stop{false};
  std::atomic<int> m_connections{0};
  std::thread m_acceptThread;
  std::vector<std::thread> m_clientThreads;
  mutable std::mutex m_mutex;
  std::vector<std::string> m_requests;
};

class TestCurlFile : public testing::Test
{
protected:
  void SetUp() override
  {
#if defined(TARGET_WINDOWS)
    WSADATA wsaData;
    ASSERT_EQ(0, WSAStartup(MAKEWORD(2, 2), &wsaData));
#endif
    m_environment.Set("no_proxy", "127.0.0.1,localhost");
    m_environment.Set("NO_PROXY", "127.0.0.1,localhost");
    ASSERT_TRUE(m_server.Start());
  }

  void TearDown() override
  {
    m_server.Stop();
#if defined(TARGET_WINDOWS)
    WSACleanup();
#endif
  }

  bool Exists(const std::string& url) { return XFILE::CCurlFile().Exists(CURL(url)); }

  int Stat(const std::string& url, struct __stat64& buffer)
  {
    XFILE::CCurlFile file;
    const int result = file.Stat(CURL(url), &buffer);
    m_statErrno = errno;
    return result;
  }

  CProbeServer m_server;
  CScopedEnvironment m_environment;
  int m_statErrno{0};
};
} // namespace

TEST_F(TestCurlFile, MissingFileProbesKeepConnection)
{
  struct __stat64 buffer{};
  EXPECT_FALSE(Exists(m_server.Url("/missing1")));
  EXPECT_FALSE(Exists(m_server.Url("/missing2")));
  EXPECT_EQ(-1, Stat(m_server.Url("/missing3"), buffer));
  EXPECT_EQ(ENOENT, m_statErrno);
  EXPECT_EQ(1, m_server.Connections());
}

TEST_F(TestCurlFile, ExistingFileIsFound)
{
  struct __stat64 buffer{};
  EXPECT_TRUE(Exists(m_server.Url("/file")));
  EXPECT_EQ(0, Stat(m_server.Url("/file"), buffer));
  EXPECT_EQ(4, buffer.st_size);
}

TEST_F(TestCurlFile, HeadNotAllowedRetriesWithGet)
{
  EXPECT_TRUE(Exists(m_server.Url("/nohead")));
  EXPECT_EQ((std::vector<std::string>{"HEAD /nohead", "GET /nohead"}), m_server.Requests());
}

TEST_F(TestCurlFile, ErrorStatusIsNotFound)
{
  struct __stat64 buffer{};
  EXPECT_FALSE(Exists(m_server.Url("/broken")));
  EXPECT_EQ(-1, Stat(m_server.Url("/broken"), buffer));
  const std::string wrongCredentials =
      "http://user:wrong@127.0.0.1:" + std::to_string(m_server.Port()) + "/private";
  EXPECT_FALSE(Exists(wrongCredentials));
  EXPECT_EQ(-1, Stat(wrongCredentials, buffer));
}

TEST_F(TestCurlFile, MissingDavFolderKeepsNextProbeWorking)
{
  EXPECT_FALSE(XFILE::CDAVDirectory().Exists(CURL(m_server.Url("/missing/", "dav"))));
  EXPECT_TRUE(Exists(m_server.Url("/file")));
}

TEST_F(TestCurlFile, FtpErrorThroughHttpProxyIsNotFound)
{
  m_environment.Set("ftp_proxy", "http://127.0.0.1:" + std::to_string(m_server.Port()));
  m_environment.Set("no_proxy", "");
  m_environment.Set("NO_PROXY", "");
  struct __stat64 buffer{};
  EXPECT_FALSE(Exists("ftp://ftp.invalid/missing"));
  EXPECT_EQ(-1, Stat("ftp://ftp.invalid/missing", buffer));
  EXPECT_EQ((std::vector<std::string>{"HEAD /missing", "HEAD /missing"}), m_server.Requests());
}

TEST_F(TestCurlFile, FtpProxyHeadNotAllowedFallsBackToGet)
{
  m_environment.Set("ftp_proxy", "http://127.0.0.1:" + std::to_string(m_server.Port()));
  m_environment.Set("no_proxy", "");
  m_environment.Set("NO_PROXY", "");
  struct __stat64 buffer{};
  EXPECT_TRUE(Exists("ftp://ftp.invalid/noheadstat"));
  EXPECT_EQ(0, Stat("ftp://ftp.invalid/noheadstat", buffer));
  EXPECT_EQ(4, buffer.st_size);
  EXPECT_EQ((std::vector<std::string>{"HEAD /noheadstat", "GET /noheadstat", "HEAD /noheadstat",
                                      "GET /noheadstat"}),
            m_server.Requests());
}

TEST_F(TestCurlFile, StatAuthenticatesWhenHeadIsRejected)
{
  struct __stat64 buffer{};
  const std::string url =
      "http://user:pass@127.0.0.1:" + std::to_string(m_server.Port()) + "/authonly";
  EXPECT_EQ(0, Stat(url, buffer));
  EXPECT_EQ(4, buffer.st_size);
}

TEST_F(TestCurlFile, HttpUrlNormalizationEncodesNonStandardChars)
{
  XFILE::CCurlFile file;
  ASSERT_TRUE(file.Open(CURL(m_server.Url(
      "/movies/\xE7\x94\xB5\xE5\xBD\xB1/\xE6\x88\x91\xE7\x9A\x84\xE7\x94\xB5\xE5\xBD\xB1 (2024) "
      "[4K].mkv",
      "dav"))));
  file.Close();

  ASSERT_TRUE(file.Open(CURL(m_server.Url("/movies/100% \"quoted\" <a>^`{c}.mkv"))));
  file.Close();

  CURL pipeAndBackslash(m_server.Url("/movies/placeholder"));
  pipeAndBackslash.SetFileName("movies/a|b\\c.mkv");
  ASSERT_TRUE(file.Open(pipeAndBackslash));
  file.Close();

  ASSERT_TRUE(file.Open(
      CURL(m_server.Url("/movies/a%20b/%E7%94%B5%2F100%25%20test.mkv?sig=a%2Bb%3Dc&exp=1"))));
  file.Close();

  ASSERT_TRUE(file.Open(CURL(m_server.Url("/movies/tab\there.mkv?mimetype=video%2fmp4"))));
  file.Close();

  ASSERT_TRUE(
      file.Open(CURL(m_server.Url("/movies/a.mkv?q=\xE7\x94\xB5\xE5\xBD\xB1 2024&bad=50%#frag"))));
  file.Close();

  ASSERT_TRUE(file.Open(CURL("http://user:pass@127.0.0.1:" + std::to_string(m_server.Port()) +
                             "/movies/my file.mkv")));
  file.Close();

  // Newer libcurl uppercases %XX hex digits in paths while older releases keep lowercase from
  // URIUtils::URLEncode(); normalize hex case for the newly-encoded path requests only.
  std::vector<std::string> requests = m_server.Requests();
  ASSERT_EQ(7u, requests.size());
  for (size_t idx = 0; idx < 3; ++idx)
  {
    std::string& req = requests[idx];
    for (size_t pos = req.find('%'); pos != std::string::npos && pos + 2 < req.size();
         pos = req.find('%', pos + 3))
    {
      for (size_t off = 1; off <= 2; ++off)
      {
        if (req[pos + off] >= 'a' && req[pos + off] <= 'f')
          req[pos + off] = static_cast<char>(req[pos + off] - ('a' - 'A'));
      }
    }
  }

  EXPECT_EQ(
      (std::vector<std::string>{
          "GET "
          "/movies/%E7%94%B5%E5%BD%B1/%E6%88%91%E7%9A%84%E7%94%B5%E5%BD%B1%20(2024)%20%5B4K%5D.mkv",
          "GET /movies/100%25%20%22quoted%22%20%3Ca%3E%5E%60%7Bc%7D.mkv",
          "GET /movies/a%7Cb%5Cc.mkv",
          "GET /movies/a%20b/%E7%94%B5%2F100%25%20test.mkv?sig=a%2Bb%3Dc&exp=1",
          "GET /movies/tab%09here.mkv?mimetype=video%2fmp4",
          "GET /movies/a.mkv?q=%e7%94%b5%e5%bd%b1%202024&bad=50%25",
          "GET /movies/my%20file.mkv",
      }),
      requests);
}

TEST_F(TestCurlFile, DavFolderOpenedByDecodedNameDoesNotListItself)
{
  CFileItemList items;
  ASSERT_TRUE(
      XFILE::CDAVDirectory().GetDirectory(CURL(m_server.Url("/movies/My Films/", "dav")), items));
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(m_server.Url("/movies/My%20Films/Extras/", "dav"), items[0]->GetPath());
}

TEST_F(TestCurlFile, DavRejectsTruncatedRawSpecialCharsAndKeepsRealOptions)
{
  CFileItemList items;
  XFILE::CDAVDirectory davDir;
  XFILE::CDAVFile davFile;

  const std::vector<std::string> truncatedPaths{
      "/movies/My Films/#1 Happy Family USA/",
      "/movies/My Films/#Alive (2020).mkv",
      "/movies/Shows/#Alive/",
      "/movies/My Films/Film #1.mkv",
      "/movies/My Films/What If?/",
      "/movies/My Films/What If?.mkv",
      "/movies/My Films/What If? (2021)/",
      "/movies/My Films/?Mystery/",
      "/movies/My Films/What If?a=1/",
      "/movies/My Films/A|B/",
      "/movies/My Films/A|B.mkv",
      "/movies/My Films/|B/",
      "/movies/My Films/A|B/C.mkv|verifypeer=false",
  };
  const CURL validTarget(m_server.Url("/movies/My Films/renamed.mkv", "dav"));

  for (const std::string& path : truncatedPaths)
  {
    const CURL url(m_server.Url(path, "dav"));
    struct __stat64 buffer{};
    EXPECT_FALSE(davDir.GetDirectory(url, items)) << path;
    EXPECT_FALSE(davDir.Remove(url)) << path;
    EXPECT_FALSE(davDir.Exists(url)) << path;
    EXPECT_FALSE(davFile.Delete(url)) << path;
    EXPECT_FALSE(davFile.Rename(url, validTarget)) << path;
    EXPECT_FALSE(davFile.Rename(validTarget, url)) << path;
    EXPECT_FALSE(davFile.Exists(url)) << path;
    EXPECT_FALSE(davFile.Open(url)) << path;
    EXPECT_FALSE(davFile.OpenForWrite(url, true)) << path;
    EXPECT_EQ(-1, davFile.Stat(url, &buffer)) << path;
  }
  const CURL leadingQueryFile(m_server.Url("/movies/My Films/?a=1.mkv", "dav"));
  EXPECT_FALSE(davFile.Delete(leadingQueryFile));
  EXPECT_FALSE(davFile.OpenForWrite(leadingQueryFile, true));
  EXPECT_TRUE(m_server.Requests().empty());

  ASSERT_TRUE(
      davDir.GetDirectory(CURL(m_server.Url("/movies/My Films/|verifypeer=false", "dav")), items));
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(m_server.Url("/movies/My%20Films/Extras/|verifypeer=false", "dav"),
            items[0]->GetPath());

  ASSERT_TRUE(
      davFile.Open(CURL(m_server.Url("/movies/My Films/a.mkv?mimetype=video%2fmp4", "dav"))));
  davFile.Close();
  EXPECT_TRUE(
      davFile.Delete(CURL(m_server.Url("/movies/My Films/a.mkv?mimetype=video%2fmp4", "dav"))));
  EXPECT_TRUE(davFile.Delete(CURL(m_server.Url("/movies/My Films/a.mkv|verifypeer=false", "dav"))));
  EXPECT_TRUE(davFile.Rename(CURL(m_server.Url("/movies/My Films/a.mkv|verifypeer=false", "dav")),
                             CURL(m_server.Url("/movies/My Films/b.mkv|verifypeer=false", "dav"))));
  EXPECT_TRUE(davDir.Remove(CURL(m_server.Url("/movies/My Films/Old/|verifypeer=false", "dav"))));

  EXPECT_EQ((std::vector<std::string>{
                "PROPFIND /movies/My%20Films/",
                "GET /movies/My%20Films/a.mkv?mimetype=video%2fmp4",
                "DELETE /movies/My%20Films/a.mkv?mimetype=video%2fmp4",
                "DELETE /movies/My%20Films/a.mkv",
                "MOVE /movies/My%20Films/a.mkv",
                "DELETE /movies/My%20Films/Old/",
            }),
            m_server.Requests());
}
