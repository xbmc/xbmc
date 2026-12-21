/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IFileDirectory.h"

#include <memory>
#include <string>

class CFileItem;

namespace XFILE
{
class CFileDirectoryFactory
{
public:
  CFileDirectoryFactory(void);
  virtual ~CFileDirectoryFactory(void);
  struct FileDirectory
  {
    std::unique_ptr<IFileDirectory> directory;
    //! What the item becomes: the archive as a folder, the only file it holds, a smart playlist
    //! under its name, or a folder without a directory, which a listing drops. Empty otherwise.
    std::shared_ptr<CFileItem> item;
  };

  static FileDirectory Create(const CURL& url,
                              const CFileItem& item,
                              const std::string& strMask = "");
};
}
