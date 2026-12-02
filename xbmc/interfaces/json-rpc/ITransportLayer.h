/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

class CVariant;

namespace JSONRPC
{
enum TransportLayerCapability
{
  Response = 0x1,
  Announcing = 0x2,
  FileDownloadRedirect = 0x4
};

#define TRANSPORT_LAYER_CAPABILITY_ALL (Response | Announcing | FileDownloadRedirect)

class ITransportLayer
{
public:
  virtual ~ITransportLayer() = default;
  //! \return false when the transport cannot serve the file, which is the default
  virtual bool PrepareDownload(const char* path, CVariant& details, std::string& protocol)
  {
    return false;
  }
  virtual int GetCapabilities() = 0;
};
} // namespace JSONRPC
