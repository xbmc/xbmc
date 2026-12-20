/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Browser side of WasmMediaLayer.h: the <video> elements of the media backends, placed
// under the GUI canvas over the video area. The video shows wherever the canvas above it
// is transparent.

mergeInto(LibraryManager.library, {
  $WasmMediaLayer : {
    videos : new Set(),
    rect : null, // video area in canvas pixels, null for the whole canvas
    canvasStyle : null, // the canvas style to restore once the last video is gone

    // A page zoom changes the canvas' CSS size but not necessarily its drawing buffer, and
    // with it the video area, so re-place the videos whenever the window resizes.
    placeAll : function() { WasmMediaLayer.videos.forEach(WasmMediaLayer.place); },

    attach : function(video) {
      video.style.cssText = 'position:fixed;z-index:0;object-fit:fill;background:transparent';
      var canvas = Module['canvas'];
      canvas.parentNode.insertBefore(video, canvas);
      if (WasmMediaLayer.videos.size === 0)
      {
        WasmMediaLayer.canvasStyle = canvas.style.cssText;
        canvas.style.position = 'relative';
        canvas.style.zIndex = '1';
        canvas.style.background = 'transparent';
        window.addEventListener('resize', WasmMediaLayer.placeAll);
      }
      WasmMediaLayer.videos.add(video);
      WasmMediaLayer.place(video);
    },

    detach : function(video) {
      WasmMediaLayer.videos.delete(video);
      video.remove();
      if (WasmMediaLayer.videos.size === 0 && WasmMediaLayer.canvasStyle !== null)
      {
        Module['canvas'].style.cssText = WasmMediaLayer.canvasStyle;
        WasmMediaLayer.canvasStyle = null;
        window.removeEventListener('resize', WasmMediaLayer.placeAll);
      }
    },

    place : function(video) {
      var canvas = Module['canvas'];
      var box = canvas.getBoundingClientRect();
      var rect = WasmMediaLayer.rect;
      var sx = canvas.width > 0 ? box.width / canvas.width : 1;
      var sy = canvas.height > 0 ? box.height / canvas.height : 1;
      var left = box.left + (rect ? rect.x * sx : 0);
      var top = box.top + (rect ? rect.y * sy : 0);
      var width = rect ? rect.width * sx : box.width;
      var height = rect ? rect.height * sy : box.height;

      // Only part of the picture is shown: size the element so that part lands on the video
      // area, and clip the rest away.
      var src = rect ? rect.source : null;
      var srcWidth = src ? src.x2 - src.x1 : 1;
      var srcHeight = src ? src.y2 - src.y1 : 1;
      if (src && srcWidth > 0 && srcHeight > 0 && (srcWidth < 1 || srcHeight < 1))
      {
        var fullWidth = width / srcWidth;
        var fullHeight = height / srcHeight;
        var cutLeft = src.x1 * fullWidth;
        var cutTop = src.y1 * fullHeight;
        video.style.left = (left - cutLeft) + 'px';
        video.style.top = (top - cutTop) + 'px';
        video.style.width = fullWidth + 'px';
        video.style.height = fullHeight + 'px';
        video.style.clipPath = 'inset(' + cutTop + 'px ' + (fullWidth - cutLeft - width) + 'px ' +
                               (fullHeight - cutTop - height) + 'px ' + cutLeft + 'px)';
        return;
      }

      video.style.left = left + 'px';
      video.style.top = top + 'px';
      video.style.width = width + 'px';
      video.style.height = height + 'px';
      video.style.clipPath = '';
    },
  },

  wasm_media_set_display_rect__deps : [ '$WasmMediaLayer' ],
  wasm_media_set_display_rect__proxy : 'sync',
  wasm_media_set_display_rect : function(x, y, width, height, sourceX1, sourceY1, sourceX2,
                                         sourceY2) {
    WasmMediaLayer.rect = width > 0 && height > 0 ? {
      x : x,
      y : y,
      width : width,
      height : height,
      source : {x1 : sourceX1, y1 : sourceY1, x2 : sourceX2, y2 : sourceY2}
    }
                                                  : null;
    WasmMediaLayer.placeAll();
  },
});
