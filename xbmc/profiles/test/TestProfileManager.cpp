/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "profiles/Profile.h"
#include "profiles/ProfileManager.h"
#include "settings/SettingsComponent.h"

#include <gtest/gtest.h>

TEST(TestProfileManager, MasterModeLetsAProfileChangeTheLibraryItMayNotWrite)
{
  const auto profileManager{CServiceBroker::GetSettingsComponent()->GetProfileManager()};
  CProfile* profile{profileManager->GetProfile(profileManager->GetCurrentProfileIndex())};
  ASSERT_NE(nullptr, profile);
  const bool couldWrite{profile->canWriteDatabases()};
  profile->setWriteDatabases(false);

  EXPECT_FALSE(profileManager->IsMasterMode());
  EXPECT_FALSE(profileManager->CanWriteDatabases());
  profileManager->SetMasterMode(true);
  EXPECT_TRUE(profileManager->IsMasterMode());
  EXPECT_TRUE(profileManager->CanWriteDatabases());

  profileManager->SetMasterMode(false);
  profile->setWriteDatabases(couldWrite);
}
