/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlatformAndroid.h"

#include "ServiceBroker.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingsManager.h"
#include "utils/log.h"
#include "windowing/android/WinSystemAndroidGLESContext.h"

#include "platform/android/activity/XBMCApp.h"
#include "platform/android/powermanagement/AndroidPowerSyscall.h"
#include "platform/android/storage/AndroidStorageProvider.h"

#include <stdlib.h>

#include <androidjni/Build.h>
#include <androidjni/Environment.h>
#include <androidjni/PackageManager.h>

namespace
{
constexpr int COLOR_TRANSPARENT = 0;
constexpr int COLOR_BLACK = static_cast<int>(0xFF000000);
} // namespace

CPlatform* CPlatform::CreateInstance()
{
  return new CPlatformAndroid();
}

bool CPlatformAndroid::InitStageOne()
{
  if (!CPlatformPosix::InitStageOne())
    return false;
  setenv("SSL_CERT_FILE", CSpecialProtocol::TranslatePath("special://xbmc/system/certs/cacert.pem").c_str(), 1);

  setenv("OS", "Linux", true); // for python scripts that check the OS

  CWinSystemAndroidGLESContext::Register();

  CAndroidPowerSyscall::Register();

  return true;
}

bool CPlatformAndroid::InitStageThree()
{
  if (!CPlatformPosix::InitStageThree())
    return false;

  CServiceBroker::GetSettingsComponent()
      ->GetSettings()
      ->GetSettingsManager()
      ->RegisterSettingsHandler(this);
  OnSettingsLoaded();

  return true;
}

void CPlatformAndroid::DeinitStageThree()
{
  CServiceBroker::GetSettingsComponent()
      ->GetSettings()
      ->GetSettingsManager()
      ->UnregisterSettingsHandler(this);

  CPlatformPosix::DeinitStageThree();
}

void CPlatformAndroid::OnSettingsLoaded()
{
  // Called again whenever a profile is loaded, so the opaque color has to be restored as well
  const bool transparent = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_GUIRENDERING_TRANSPARENTVIDEOLAYOUT);
  if (transparent)
    CLog::Log(LOGINFO, "XBMCApp: VideoLayout view was set to transparent.");

  CXBMCApp::Get().SetVideoLayoutBackgroundColor(transparent ? COLOR_TRANSPARENT : COLOR_BLACK);
}

void CPlatformAndroid::PlatformSyslog()
{
  CLog::Log(
      LOGINFO,
      "Product: {}, Device: {}, Board: {} - Manufacturer: {}, Brand: {}, Model: {}, Hardware: {}",
      CJNIBuild::PRODUCT, CJNIBuild::DEVICE, CJNIBuild::BOARD, CJNIBuild::MANUFACTURER,
      CJNIBuild::BRAND, CJNIBuild::MODEL, CJNIBuild::HARDWARE);

  std::string extstorage;
  const bool extready = CAndroidStorageProvider::GetExternalStorage(extstorage);
  CLog::Log(
      LOGINFO, "External storage path = {}; status = {}; Permissions = {}{}", extstorage,
      extready ? "ok" : "nok",
      CJNIEnvironment::isExternalStorageManager() ? "MANAGE_EXTERNAL_STORAGE " : "",
      CJNIContext::checkCallingOrSelfPermission("android.permission.WRITE_EXTERNAL_STORAGE") ==
              CJNIPackageManager::PERMISSION_GRANTED
          ? "WRITE_EXTERNAL_STORAGE"
          : "");
}
