/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebBackendProcess.h"
#include "web/test/FakeWebBackend.h"
#include "web/test/FakeWebEngineTransport.h"

#include <gtest/gtest.h>

using namespace KODI::WEB;

TEST(TestWebBackendFactory, UsesProcessBackendWhenProgramAndTransportAreAvailable)
{
  unsigned int transportsCreated = 0;
  unsigned int platformsCreated = 0;
  auto backend = CreateWebBackendForEngine(
      "engine",
      [&]
      {
        ++transportsCreated;
        return std::make_shared<CFakeWebEngineTransport>();
      },
      [&]
      {
        ++platformsCreated;
        return std::make_unique<CFakeWebBackend>();
      });

  EXPECT_NE(dynamic_cast<CWebBackendProcess*>(backend.get()), nullptr);
  EXPECT_EQ(transportsCreated, 1U);
  EXPECT_EQ(platformsCreated, 0U);
}

TEST(TestWebBackendFactory, UsesPlatformBackendWhenThereIsNoProgram)
{
  unsigned int transportsCreated = 0;
  unsigned int platformsCreated = 0;
  auto backend = CreateWebBackendForEngine(
      "",
      [&]
      {
        ++transportsCreated;
        return std::make_shared<CFakeWebEngineTransport>();
      },
      [&]
      {
        ++platformsCreated;
        return std::make_unique<CFakeWebBackend>();
      });

  EXPECT_NE(dynamic_cast<CFakeWebBackend*>(backend.get()), nullptr);
  EXPECT_EQ(transportsCreated, 0U);
  EXPECT_EQ(platformsCreated, 1U);
}

TEST(TestWebBackendFactory, UsesPlatformBackendWhenTransportIsUnavailable)
{
  unsigned int platformsCreated = 0;
  auto backend = CreateWebBackendForEngine(
      "engine", [] { return std::shared_ptr<IWebEngineTransport>{}; },
      [&]
      {
        ++platformsCreated;
        return std::make_unique<CFakeWebBackend>();
      });

  EXPECT_NE(dynamic_cast<CFakeWebBackend*>(backend.get()), nullptr);
  EXPECT_EQ(platformsCreated, 1U);
}

TEST(TestWebBackendFactory, ReturnsNoBackendWhenNeitherFactoryCanProvideOne)
{
  auto backend = CreateWebBackendForEngine("engine", []
                                           { return std::shared_ptr<IWebEngineTransport>{}; }, {});

  EXPECT_EQ(backend, nullptr);
}
