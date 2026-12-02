/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "ServiceBroker.h"
#include "interfaces/json-rpc/DatabaseOperations.h"
#include "interfaces/json-rpc/GUIOperations.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/Variant.h"

#include <gtest/gtest.h>

using namespace JSONRPC;

//! \brief The video frame alone cannot be captured while no video plays
TEST(TestFailureReasons, AVideoScreenshotWithNothingPlayingIsNothingPlaying)
{
  CVariant params(CVariant::VariantTypeObject);
  params["content"] = "video";

  CVariant result;
  EXPECT_EQ(FailedToExecute, CGUIOperations::TakeScreenshot(params, result));
  EXPECT_EQ("nothing-playing", result["reason"].asString());
}

//! \brief Screenshot deletion is off unless advancedsettings turns it on
TEST(TestFailureReasons, DeletingScreenshotsWhileItIsOffIsFeatureDisabled)
{
  CVariant result;
  EXPECT_EQ(Unavailable,
            CGUIOperations::DeleteScreenshots(CVariant(CVariant::VariantTypeObject), result));
  EXPECT_EQ("feature-disabled", result["reason"].asString());
}

//! \brief With no screenshot folder there is nothing to delete, named or not
TEST(TestFailureReasons, DeletingScreenshotsWithNoFolderIsNoScreenshotFolder)
{
  bool& allowed{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_jsonAllowScreenshotDeletion};
  const bool wasAllowed{allowed};
  allowed = true;
  const CScopedSetting folder(CSettings::SETTING_DEBUG_SCREENSHOTPATH, "");

  for (const char* file : {"", "screenshot00000.png"})
  {
    SCOPED_TRACE(file);
    CVariant params(CVariant::VariantTypeObject);
    params["file"] = file;
    CVariant result;
    EXPECT_EQ(Unavailable, CGUIOperations::DeleteScreenshots(params, result));
    EXPECT_EQ("no-screenshot-folder", result["reason"].asString());
  }

  allowed = wasAllowed;
}

TEST(TestFailureReasons, ADatabaseNotYetOpenedIsDatabaseNotOpen)
{
  // Suites that run earlier may have brought every database up; this needs the video one down.
  CDatabaseManager& manager{CServiceBroker::GetDatabaseManager()};
  const bool wasInitialized{manager.CanOpen("MyVideos")};
  if (wasInitialized)
    manager.Deinitialize();

  CVariant params(CVariant::VariantTypeObject);
  params["type"] = "videos";

  CVariant result;
  EXPECT_EQ(FailedToExecute, CDatabaseOperations::GetDatabaseName(params, result));
  EXPECT_EQ("database-not-open", result["reason"].asString());
  EXPECT_EQ("videos", result["target"]["type"].asString());

  if (wasInitialized)
    EXPECT_TRUE(manager.Initialize());
}
