/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AppThreadHelper.h"

#include "ServiceBroker.h"
#include "messaging/ApplicationMessenger.h"

#include <memory>
#include <utility>

namespace
{
struct PostedWork
{
  KODI::MESSAGING::ThreadMessageCallback message;
  std::function<void()> work;
};

void RunPostedWork(void* userptr)
{
  const std::unique_ptr<PostedWork> posted{static_cast<PostedWork*>(userptr)};
  posted->work();
}
} // namespace

void KODI::MESSAGING::HELPERS::PostToAppThread(std::function<void()> work)
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;

  auto* posted = new PostedWork; // Freed by RunPostedWork()
  posted->work = std::move(work);
  posted->message = {&RunPostedWork, posted};
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, static_cast<void*>(&posted->message));
}
