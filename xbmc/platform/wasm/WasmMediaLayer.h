/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// The <video> elements the media backends play in, under the GUI canvas; implemented in
// media_layer.js.

extern "C"
{
  // Where the video goes, in canvas pixels; an empty rectangle means the whole canvas. The
  // source is the part of the picture shown there, as fractions of the frame: 0, 0, 1, 1 for
  // all of it.
  void wasm_media_set_display_rect(int x,
                                   int y,
                                   int width,
                                   int height,
                                   double sourceX1,
                                   double sourceY1,
                                   double sourceX2,
                                   double sourceY2);
}
