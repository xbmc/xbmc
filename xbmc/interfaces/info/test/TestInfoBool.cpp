/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "guilib/GUIListItem.h"
#include "guilib/guiinfo/SystemGUIInfo.h"
#include "interfaces/info/InfoBool.h"

#include <thread>
#include <utility>

#include <gtest/gtest.h>

using namespace INFO;
using namespace KODI::GUILIB::GUIINFO;

namespace
{
class CTestInfoBool : public InfoBool
{
public:
  explicit CTestInfoBool(unsigned int& refreshCounter) : InfoBool("test", 0, refreshCounter)
  {
    m_listItemDependent = true;
  }

private:
  bool Evaluate(int, const CGUIListItem* item) const override { return item != nullptr; }
};

class CRefreshingSystemInfo : public CSystemGUIInfo
{
public:
  explicit CRefreshingSystemInfo(InfoBool& expression) : m_expression(&expression) {}

  bool GetBool(bool& value,
               const CGUIListItem* item,
               int contextWindow,
               const CGUIInfo& info) const override
  {
    // Finish the item-less refresh during the first lookup of "true".
    if (auto* expression = std::exchange(m_expression, nullptr))
      std::thread([&] { m_refreshResult = expression->Get(contextWindow); }).join();

    return CSystemGUIInfo::GetBool(value, item, contextWindow, info);
  }

  bool RefreshResult() const { return m_refreshResult; }

private:
  mutable InfoBool* m_expression;
  mutable bool m_refreshResult{false};
};
} // namespace

TEST(TestInfoBool, ItemEvaluationDoesNotPoisonCachedValue)
{
  unsigned int refreshCounter = 1;
  CTestInfoBool info(refreshCounter);

  EXPECT_FALSE(info.Get(0));

  const CGUIListItem item;
  EXPECT_TRUE(info.Get(0, &item));
  EXPECT_FALSE(info.Get(0));
}

TEST(TestInfoBool, ItemEvaluationPreservesConcurrentRefresh)
{
  CGUIInfoManager infoMgr;
  infoMgr.ResetCache();
  const auto info = infoMgr.Register("true | ListItem.IsFolder");
  ASSERT_TRUE(info);
  ASSERT_TRUE(info->ListItemDependent());

  CRefreshingSystemInfo provider{*info};
  infoMgr.GetInfoProviders().RegisterProvider(&provider, false);

  const CGUIListItem item;
  EXPECT_TRUE(info->Get(0, &item));
  EXPECT_TRUE(provider.RefreshResult());
  EXPECT_TRUE(info->Get(0));

  infoMgr.GetInfoProviders().UnregisterProvider(&provider);
}
