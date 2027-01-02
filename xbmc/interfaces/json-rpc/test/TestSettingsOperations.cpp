/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "interfaces/json-rpc/SettingsOperations.h"
#include "utils/Variant.h"

#include <gtest/gtest.h>

using namespace JSONRPC;

namespace
{
constexpr const char* NUMBER_SETTING = "subtitles.marginvertical";

CVariant SettingParams(const char* setting, const CVariant& value)
{
  CVariant params(CVariant::VariantTypeObject);
  params["setting"] = setting;
  params["value"] = value;
  return params;
}
} // namespace

TEST(TestSettingsOperations, SetSettingValueAcceptsAnIntegerForANumberSetting)
{
  CVariant readParams(CVariant::VariantTypeObject);
  readParams["setting"] = NUMBER_SETTING;
  CVariant before;
  ASSERT_EQ(OK, CSettingsOperations::GetSettingValue(readParams, before));

  CVariant result;
  const JSONRPC_STATUS status =
      CSettingsOperations::SetSettingValue(SettingParams(NUMBER_SETTING, 7), result);

  CVariant after;
  const JSONRPC_STATUS readStatus = CSettingsOperations::GetSettingValue(readParams, after);

  // restore before asserting so a failure cannot leak the value into other tests
  CVariant restore;
  EXPECT_EQ(OK, CSettingsOperations::SetSettingValue(SettingParams(NUMBER_SETTING, before["value"]),
                                                     restore));

  ASSERT_EQ(OK, status);
  ASSERT_EQ(OK, readStatus);
  EXPECT_EQ(7.0, after["value"].asDouble());
}
