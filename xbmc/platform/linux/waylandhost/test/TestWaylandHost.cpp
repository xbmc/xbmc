/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "threads/Event.h"

#include "platform/linux/waylandhost/WaylandHost.h"
#include "platform/posix/utils/FileHandle.h"

#include <memory>
#include <string>

#include <dirent.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace KODI::WAYLANDHOST;

namespace
{

std::string RenderDevicePath()
{
  DIR* dri = opendir("/dev/dri");
  if (!dri)
    return {};

  std::string path;
  while (const dirent* entry = readdir(dri))
  {
    if (entry->d_name[0] != 'r')
      continue;
    const std::string candidate = std::string("/dev/dri/") + entry->d_name;
    struct stat st{};
    if (stat(candidate.c_str(), &st) == 0 && S_ISCHR(st.st_mode))
      path = candidate;
  }
  closedir(dri);
  return path;
}

class CConnectionObserver : public IWaylandHostObserver
{
public:
  void OnSurfaceMapped(CWaylandSurface&) override {}
  void OnSurfaceUnmapped(CWaylandSurface&) override {}
  void OnSurfaceDestroyed(CWaylandSurface&) override {}
  void OnSurfaceFrame(CWaylandSurface&, std::shared_ptr<CWaylandBuffer>) override {}
  void OnClientConnectionEnded() override { m_ended.Set(); }
  void OnHostEnded() override {}

  CEvent m_ended;
};

} // namespace

TEST(TestWaylandHost, ServesTheClientItIsHanded)
{
  const std::string renderDevice = RenderDevicePath();
  if (renderDevice.empty())
    GTEST_SKIP() << "no render device";

  CConnectionObserver observer;
  WaylandHostConfig config;
  config.renderDevicePath = renderDevice;

  CWaylandHost host(observer, config);
  ASSERT_TRUE(host.Start());

  int fds[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds), 0);
  host.ServeClient(KODI::UTILS::POSIX::CFileHandle(fds[0]));
  close(fds[1]);

  ASSERT_TRUE(observer.m_ended.Wait());
  host.Stop();
}
