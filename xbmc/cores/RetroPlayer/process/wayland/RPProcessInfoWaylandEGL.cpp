/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RPProcessInfoWaylandEGL.h"

using namespace KODI;
using namespace RETRO;

CRPProcessInfoWaylandEGL::CRPProcessInfoWaylandEGL() : CRPProcessInfoEGL("Wayland")
{
}

std::unique_ptr<CRPProcessInfo> CRPProcessInfoWaylandEGL::Create()
{
  return std::make_unique<CRPProcessInfoWaylandEGL>();
}

void CRPProcessInfoWaylandEGL::Register()
{
  CRPProcessInfo::RegisterProcessControl(CRPProcessInfoWaylandEGL::Create);
}
