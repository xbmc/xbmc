/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ServiceBroker.h"
#include "guilib/test/TestGUIStubs.h"
#include "rendering/IPageDrawer.h"
#include "utils/Geometry.h"
#include "windowing/PageLayer.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace KODI::WINDOWING::TEST
{
struct DrawerCalls
{
  std::vector<std::string> calls;
  std::vector<CRect> draws;
};

//! Takes a picture whose width is not 0, which names it in the calls
class CFakeDrawer : public KODI::RENDERING::IPageDrawer
{
public:
  explicit CFakeDrawer(std::shared_ptr<DrawerCalls> calls) : m_calls(std::move(calls)) {}

  bool SetBuffer(const PageBuffer& buffer) override
  {
    m_calls->calls.push_back("set " + std::to_string(buffer.width));
    return buffer.width != 0;
  }
  void Clear() override { m_calls->calls.emplace_back("clear"); }
  void Draw(const CRect& screenPixels) override { m_calls->draws.push_back(screenPixels); }

private:
  const std::shared_ptr<DrawerCalls> m_calls;
};

class CTestPageLayer : public ::testing::Test
{
protected:
  CTestPageLayer() : m_previous(CServiceBroker::GetWinSystem())
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
  }

  ~CTestPageLayer() override
  {
    if (m_previous)
      CServiceBroker::RegisterWinSystem(m_previous);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previous;
  std::shared_ptr<DrawerCalls> m_calls{std::make_shared<DrawerCalls>()};
};
} // namespace KODI::WINDOWING::TEST
