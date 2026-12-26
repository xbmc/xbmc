/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/IPageDrawer.h"

#include <memory>

namespace KODI::RENDERING
{

//! A drawer of DMA-BUF page buffers with OpenGL ES, each imported through EGL as a texture.
std::unique_ptr<IPageDrawer> CreatePageDrawerGLES();

} // namespace KODI::RENDERING
