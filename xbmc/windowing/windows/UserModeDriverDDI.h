/*
 *  Copyright (C) 2027 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Minimal declarations of the Direct3D 10/11 user mode driver interface (DDI), limited to what
// is needed to hook resource creation in the display driver. The complete interface is declared
// in d3d10umddi.h, which is only available in the Windows Driver Kit (WDK).
//
// Names and memory layout must match the WDK. Members not used by Kodi are declared as opaque
// pointers, and trailing members are omitted: these structures are allocated by the D3D runtime
// and must only be accessed through the pointers received in the hooks.

#include <cstddef>

#include <windows.h>
#include <winternl.h>
#pragma warning(push)
#pragma warning(disable : 4091)
#include <d3dkmthk.h>
#include <dxgicommon.h>
#include <dxgiddi.h>
#include <dxgiformat.h>
#pragma warning(pop)

struct D3D10DDI_HADAPTER
{
  void* pDrvPrivate;
};

struct D3D10DDI_HDEVICE
{
  void* pDrvPrivate;
};

struct D3D10DDI_HRESOURCE
{
  void* pDrvPrivate;
};

struct D3D10DDI_HRTRESOURCE
{
  void* handle;
};

struct D3D10DDIARG_CREATERESOURCE
{
  const void* pMipInfoList;
  const void* pInitialDataUP;
  UINT ResourceDimension;
  UINT Usage;
  UINT BindFlags;
  UINT MapFlags;
  UINT MiscFlags;
  DXGI_FORMAT Format;
  DXGI_SAMPLE_DESC SampleDesc;
  UINT MipLevels;
  UINT ArraySize;
  DXGI_DDI_PRIMARY_DESC* pPrimaryDesc;
};

using PFND3D10DDI_CREATERESOURCE = void(APIENTRY*)(D3D10DDI_HDEVICE,
                                                   const D3D10DDIARG_CREATERESOURCE*,
                                                   D3D10DDI_HRESOURCE,
                                                   D3D10DDI_HRTRESOURCE);

struct D3D10DDI_DEVICEFUNCS
{
  void* reserved[58]; // function pointers preceding pfnCreateResource
  PFND3D10DDI_CREATERESOURCE pfnCreateResource;
};

struct D3D10DDIARG_CREATEDEVICE
{
  void* hRTDevice;
  UINT Interface;
  UINT Version;
  const void* pKTCallbacks;
  D3D10DDI_DEVICEFUNCS* pDeviceFuncs;
};

using PFND3D10DDI_CREATEDEVICE = HRESULT(APIENTRY*)(D3D10DDI_HADAPTER, D3D10DDIARG_CREATEDEVICE*);

struct D3D10DDI_ADAPTERFUNCS
{
  void* pfnCalcPrivateDeviceSize;
  PFND3D10DDI_CREATEDEVICE pfnCreateDevice;
};

struct D3D10DDIARG_OPENADAPTER
{
  void* hRTAdapter;
  D3D10DDI_HADAPTER hAdapter;
  UINT Interface;
  UINT Version;
  const void* pAdapterCallbacks;
  D3D10DDI_ADAPTERFUNCS* pAdapterFuncs;
};

using PFND3D10DDI_OPENADAPTER = HRESULT(APIENTRY*)(D3D10DDIARG_OPENADAPTER*);

// Offsets as in the WDK
#if defined(_WIN64)
static_assert(offsetof(D3D10DDIARG_CREATERESOURCE, pPrimaryDesc) == 56);
static_assert(offsetof(D3D10DDI_DEVICEFUNCS, pfnCreateResource) == 464);
static_assert(offsetof(D3D10DDIARG_CREATEDEVICE, pDeviceFuncs) == 24);
static_assert(offsetof(D3D10DDI_ADAPTERFUNCS, pfnCreateDevice) == 8);
static_assert(offsetof(D3D10DDIARG_OPENADAPTER, pAdapterFuncs) == 32);
#else
static_assert(offsetof(D3D10DDIARG_CREATERESOURCE, pPrimaryDesc) == 48);
static_assert(offsetof(D3D10DDI_DEVICEFUNCS, pfnCreateResource) == 232);
static_assert(offsetof(D3D10DDIARG_CREATEDEVICE, pDeviceFuncs) == 16);
static_assert(offsetof(D3D10DDI_ADAPTERFUNCS, pfnCreateDevice) == 4);
static_assert(offsetof(D3D10DDIARG_OPENADAPTER, pAdapterFuncs) == 20);
#endif
