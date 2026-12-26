/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#ifndef C_API_ADDONINSTANCE_VIDEO_PROCESSOR_H
#define C_API_ADDONINSTANCE_VIDEO_PROCESSOR_H

#include "../addon_base.h"
#include "inputstream.h"

#ifdef __cplusplus
extern "C"
{
#endif /* __cplusplus */

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Graphics system of the textures, which depends on the platform.
  typedef enum VIDEO_PROCESSOR_GRAPHICS
  {
    VIDEO_PROCESSOR_GRAPHICS_UNKNOWN = 0,
    VIDEO_PROCESSOR_GRAPHICS_GLES = 1, ///< names of GL_TEXTURE_2D, no device
    VIDEO_PROCESSOR_GRAPHICS_D3D11 = 2, ///< ID3D11ShaderResourceView* and ID3D11Device*
  } VIDEO_PROCESSOR_GRAPHICS;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Planes of a 4:2:0 picture. More than 8 bits are stored in 16.
  typedef enum VIDEO_PROCESSOR_LAYOUT
  {
    VIDEO_PROCESSOR_LAYOUT_UNKNOWN = 0,
    VIDEO_PROCESSOR_LAYOUT_PLANAR = 1, ///< Y, U and V, in the low bits
    VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR = 2, ///< Y and UV, in the high bits
  } VIDEO_PROCESSOR_LAYOUT;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Arrangement of the two views of a 3D picture.
  typedef enum VIDEO_PROCESSOR_STEREO
  {
    VIDEO_PROCESSOR_STEREO_NONE = 0,
    VIDEO_PROCESSOR_STEREO_LEFT_RIGHT = 1,
    VIDEO_PROCESSOR_STEREO_TOP_BOTTOM = 2,
  } VIDEO_PROCESSOR_STEREO;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Color and static HDR metadata. The metadata is 0 when unknown.
  typedef struct VIDEO_PROCESSOR_COLOR
  {
    enum INPUTSTREAM_COLORSPACE space;
    enum INPUTSTREAM_COLORRANGE range;
    enum INPUTSTREAM_COLORPRIMARIES primaries;
    enum INPUTSTREAM_COLORTRC transfer;
    float max_luminance; ///< of the mastering display, in cd/m2
    float min_luminance;
    unsigned int max_cll;
    unsigned int max_fall;
  } VIDEO_PROCESSOR_COLOR;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The current mode of the display, to choose the output for.
  typedef struct VIDEO_PROCESSOR_DISPLAY
  {
    unsigned int width;
    unsigned int height;
    double fps;
    bool hdr;
  } VIDEO_PROCESSOR_DISPLAY;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The source pictures.
  typedef struct VIDEO_PROCESSOR_STREAM
  {
    enum VIDEO_PROCESSOR_GRAPHICS graphics;
    void* device; ///< of the graphics system, or NULL
    enum VIDEO_PROCESSOR_LAYOUT layout;
    unsigned int bit_depth;
    unsigned int width;
    unsigned int height;
    enum VIDEO_PROCESSOR_STEREO stereo;
    double fps; ///< 0 when unknown
    struct VIDEO_PROCESSOR_DISPLAY display;
    struct VIDEO_PROCESSOR_COLOR color; ///< with the light levels of the first picture
  } VIDEO_PROCESSOR_STREAM;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The pictures to render.
  typedef struct VIDEO_PROCESSOR_OUTPUT
  {
    unsigned int width;
    unsigned int height;
    double fps; ///< ignored when the rate of the source is unknown
    struct VIDEO_PROCESSOR_COLOR color;
  } VIDEO_PROCESSOR_OUTPUT;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief A source picture in memory.
  typedef struct VIDEO_PROCESSOR_PICTURE
  {
    uint64_t id;
    double pts; ///< in microseconds, or STREAM_NOPTS_VALUE
    struct
    {
      const uint8_t* data; ///< NULL when the CPU cannot read it
      int stride;
      int dma_fd; ///< DMA-BUF owned by Kodi, or -1
      unsigned int dma_offset;
      uint64_t dma_modifier;
    } planes[3];
  } VIDEO_PROCESSOR_PICTURE;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief A source picture on the GPU.
  typedef struct VIDEO_PROCESSOR_TEXTURES
  {
    uint64_t id;
    double pts;
    uintptr_t planes[3]; ///< as VIDEO_PROCESSOR_GRAPHICS says, with UV in red and green
    float scale; ///< brings the sampled values to 0..1
  } VIDEO_PROCESSOR_TEXTURES;

  struct AddonInstance_VideoProcessor;
  typedef struct KodiToAddonFuncTable_VideoProcessor /* internal */
  {
    KODI_HANDLE addonInstance;
    bool(__cdecl* open)(const struct AddonInstance_VideoProcessor* instance,
                        const struct VIDEO_PROCESSOR_STREAM* stream,
                        struct VIDEO_PROCESSOR_OUTPUT* output);
    void(__cdecl* reset)(const struct AddonInstance_VideoProcessor* instance);
    void(__cdecl* submit)(const struct AddonInstance_VideoProcessor* instance,
                          const struct VIDEO_PROCESSOR_PICTURE* picture);
    bool(__cdecl* render)(const struct AddonInstance_VideoProcessor* instance,
                          const struct VIDEO_PROCESSOR_TEXTURES* current,
                          const struct VIDEO_PROCESSOR_TEXTURES* next,
                          double position,
                          uintptr_t output[3]);
    void(__cdecl* release_graphics)(const struct AddonInstance_VideoProcessor* instance);
  } KodiToAddonFuncTable_VideoProcessor;

  typedef struct AddonInstance_VideoProcessor /* internal */
  {
    struct KodiToAddonFuncTable_VideoProcessor* toAddon;
  } AddonInstance_VideoProcessor;

#ifdef __cplusplus
} /* extern "C" */
#endif /* __cplusplus */

#endif /* !C_API_ADDONINSTANCE_VIDEO_PROCESSOR_H */
