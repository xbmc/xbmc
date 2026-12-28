/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MusicLibraryJob.h"

#include "filesystem/WaitForServer.h"
#include "music/MusicDatabase.h"

CMusicLibraryJob::CMusicLibraryJob() = default;

CMusicLibraryJob::~CMusicLibraryJob() = default;

bool CMusicLibraryJob::DoWork()
{
  // A file or folder that isn't found is taken for gone
  const XFILE::CWaitForServer wait;

  CMusicDatabase db;
  if (!db.Open())
    return false;

  return Work(db);
}
