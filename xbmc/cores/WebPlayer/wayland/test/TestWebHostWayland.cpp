/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/wayland/WebHostWayland.h"
#include "filesystem/SpecialProtocol.h"

#include "platform/linux/waylandhost/WaylandHost.h"
#include "platform/posix/utils/FileHandle.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace KODI::WEB;
using KODI::UTILS::POSIX::CFileHandle;

namespace
{

class CNoClients : public KODI::WAYLANDHOST::IWaylandHostObserver
{
public:
  void OnSurfaceMapped(KODI::WAYLANDHOST::CWaylandSurface&) override {}
  void OnSurfaceUnmapped(KODI::WAYLANDHOST::CWaylandSurface&) override {}
  void OnSurfaceDestroyed(KODI::WAYLANDHOST::CWaylandSurface&) override {}
  void OnSurfaceFrame(KODI::WAYLANDHOST::CWaylandSurface&,
                      std::shared_ptr<KODI::WAYLANDHOST::CWaylandBuffer>) override
  {
  }
  void OnClientExited(pid_t, int) override {}
  void OnWebViewUnavailable(const std::string&, const std::string&) override { ++unavailable; }

  int unavailable{0};
};

// a pipe reports its end only once no descriptor of its write end is left
bool WriteEndIsClosed(int readEnd)
{
  char byte;
  return read(readEnd, &byte, 1) == 0;
}

} // unnamed namespace

TEST(TestWebHostWayland, NamesAreSingleSafePathComponents)
{
  const CWebHostWayland host;

  EXPECT_TRUE(host.IsValidName("default"));
  EXPECT_TRUE(host.IsValidName("webapp.example-1_2"));
  EXPECT_FALSE(host.IsValidName(""));
  EXPECT_FALSE(host.IsValidName("."));
  EXPECT_FALSE(host.IsValidName(".."));
  EXPECT_FALSE(host.IsValidName("a/b"));
  EXPECT_FALSE(host.IsValidName("a b"));
  EXPECT_FALSE(host.IsValidName(std::string(1024, 'a')));
}

TEST(TestWebHostWayland, AFileThatCannotBeOpenedIsNotAdded)
{
  if (geteuid() == 0)
    GTEST_SKIP() << "root opens a file of mode 000";

  const std::string path = CSpecialProtocol::TranslatePath("special://temp/webhost-unreadable");
  std::ofstream(path) << "||ads.example^\n";
  ASSERT_EQ(chmod(path.c_str(), 0), 0);
  CWebHostWayland host;

  EXPECT_FALSE(host.AddUserScript("profile", "unreadable.js", path));
  EXPECT_FALSE(host.AddContentFilter("profile", "unreadable.txt", path));

  std::remove(path.c_str());
}

TEST(TestWebHostWayland, AMissingFileIsNotAdded)
{
  CWebHostWayland host;

  EXPECT_FALSE(host.AddUserScript("profile", "missing.js", "special://temp/webhost-missing"));
  EXPECT_FALSE(host.AddContentFilter("profile", "missing.txt", "special://temp/webhost-missing"));
}

TEST(TestWebHostWayland, TheFileOfADroppedTaskIsClosed)
{
  int script[2];
  int filter[2];
  ASSERT_EQ(pipe2(script, O_CLOEXEC | O_NONBLOCK), 0);
  ASSERT_EQ(pipe2(filter, O_CLOEXEC | O_NONBLOCK), 0);
  const CFileHandle scriptEnd(script[0]);
  const CFileHandle filterEnd(filter[0]);
  CNoClients observer;
  // a host that was not started drops what it is asked to do
  KODI::WAYLANDHOST::CWaylandHost host(observer, {});

  host.WebViewAddUserScript("profile", "script.js", CFileHandle(script[1]), 0);
  host.WebViewAddContentFilter("profile", "filter.txt", CFileHandle(filter[1]), 0);

  EXPECT_TRUE(WriteEndIsClosed(scriptEnd));
  EXPECT_TRUE(WriteEndIsClosed(filterEnd));
}

TEST(TestWebHostWayland, AWantViewWithoutAClientIsDropped)
{
  CNoClients observer;
  KODI::WAYLANDHOST::CWaylandHost host(observer, {});
  // the test runs the posted task in place of the host thread
  host.GetTaskQueue()->Open();
  host.WebWantView("profile", "");
  host.GetTaskQueue()->Run();

  EXPECT_EQ(observer.unavailable, 0);
}
