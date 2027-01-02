/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "filesystem/OverrideFile.h"

#include <string>

namespace XFILE
{
/*!
 \brief A title of a DVD, or its menu (dvd://<disc>/title/NN and dvd://<disc>/menu).

 It exists where the disc does, with the size and time of the disc's file, but can't be opened: a
 title is parts of the disc's video objects, which only playing the disc puts together.
 */
class CDVDFile : public COverrideFile
{
public:
  CDVDFile() : COverrideFile(false) {}
  ~CDVDFile() override = default;

  bool Open(const CURL& url) override { return false; }

protected:
  std::string TranslatePath(const CURL& url) override;
};
} // namespace XFILE
