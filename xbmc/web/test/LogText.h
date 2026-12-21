/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "CompileInfo.h"
#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <cstdint>
#include <string>
#include <vector>

namespace KODI::WEB
{

//! Kodi's log file, written from construction until Text() or destruction.
class CLogText
{
public:
  CLogText() { CServiceBroker::GetLogging().Initialize(Folder()); }

  ~CLogText()
  {
    CServiceBroker::GetLogging().Deinitialize();
    XFILE::CFile::Delete(Path(".log"));
    XFILE::CFile::Delete(Path(".old.log"));
  }

  std::string Text() const
  {
    CServiceBroker::GetLogging().Deinitialize();
    std::vector<uint8_t> content;
    XFILE::CFile().LoadFile(Path(".log"), content);
    return std::string(content.begin(), content.end());
  }

private:
  static std::string Folder() { return CSpecialProtocol::TranslatePath("special://temp/"); }

  static std::string Path(const char* extension)
  {
    std::string name = CCompileInfo::GetAppName();
    StringUtils::ToLower(name);
    return Folder() + name + extension;
  }
};

} // namespace KODI::WEB
