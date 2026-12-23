/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/D3DResource.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

/*!
 * \brief Render target for the part of the GUI that shows above a page, in the window system's top
 * layer: a swap chain with alpha in the DirectComposition tree above the page, see
 * CWinSystemBase::BeginTopLayer. The GUI renders into a texture of its own, which keeps what partial
 * updates leave, and the texture goes to the swap chain once Kodi presented its own frame.
 */
class CTopLayerDX
{
public:
  /*!
   * \brief Render to the layer, cleared where the scissor box lets the GUI draw anew, from now on.
   * \param target the window system's top layer
   * \return false if the layer cannot be created
   */
  bool Begin(IDXGISwapChain1* target);
  void End();

  /*!
   * \brief Render to Kodi's back buffer again in between.
   * \return true if rendering went to the layer, Resume must be called then
   */
  bool Suspend();
  void Resume();

  //! Show what the layer got since the last call; after Kodi presented its own frame
  void Present();

  void Release();

private:
  bool Create(unsigned int width, unsigned int height);

  Microsoft::WRL::ComPtr<IDXGISwapChain1> m_target;
  CD3DTexture m_texture;
  unsigned int m_width{0};
  unsigned int m_height{0};
  bool m_bound{false};
  bool m_dirty{false};
};
