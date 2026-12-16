/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RPProcessInfoWasm.h"

using namespace KODI;
using namespace RETRO;

CRPProcessInfoWasm::CRPProcessInfoWasm() : CRPProcessInfo("WebAssembly")
{
}

std::unique_ptr<CRPProcessInfo> CRPProcessInfoWasm::Create()
{
  return std::make_unique<CRPProcessInfoWasm>();
}

void CRPProcessInfoWasm::Register()
{
  CRPProcessInfo::RegisterProcessControl(CRPProcessInfoWasm::Create);
}
