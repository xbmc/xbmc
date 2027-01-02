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

// An addition that keeps add-ons working goes to the end of a structure that is passed by pointer
// or of a function table, and raises ADDON_INSTANCE_VERSION_VIDEOPROCESSOR. Any other change also
// raises ADDON_INSTANCE_VERSION_VIDEOPROCESSOR_MIN.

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
    struct INPUTSTREAM_MASTERING_METADATA mastering; ///< with the luminances in cd/m2
    unsigned int max_cll;
    unsigned int max_fall;
  } VIDEO_PROCESSOR_COLOR;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief What the pictures before or after an add-on are like.
  ///
  /// An output of any size is shown in the display ratio of the decoded picture,
  /// and so is each view of a 3D output. When the add-on changes the layout of
  /// views in full size, such as 3840x1080, it is the ratio of one of them.
  /// Unless the container states that ratio, Kodi takes views for full size only
  /// when the ratio of the whole decoded picture is above 2.6:1 side by side, or
  /// below 1.25:1 top and bottom. Others, such as 2560x1024, are stretched.
  typedef struct VIDEO_PROCESSOR_FORMAT
  {
    unsigned int width;
    unsigned int height;
    enum VIDEO_PROCESSOR_STEREO stereo;
    double fps; ///< 0 when unknown
    struct VIDEO_PROCESSOR_COLOR color; ///< with the light levels of the first picture
  } VIDEO_PROCESSOR_FORMAT;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The display in its current mode, to choose the output for.
  ///
  /// The luminances are those that it reports, in cd/m2, and 0 when unknown.
  typedef struct VIDEO_PROCESSOR_DISPLAY
  {
    unsigned int width;
    unsigned int height;
    double fps;
    bool hdr; ///< PQ output is shown as such, otherwise Kodi maps it to SDR
    float max_luminance;
    float max_average_luminance; ///< of a whole picture
    float min_luminance;
  } VIDEO_PROCESSOR_DISPLAY;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The stream and the place of the add-on in it.
  typedef struct VIDEO_PROCESSOR_STREAM
  {
    const char* codec; ///< as FFmpeg names it
    const uint8_t* extra_data; ///< of the codec, valid during the call
    size_t extra_data_size;
    enum VIDEO_PROCESSOR_GRAPHICS graphics;
    void* device; ///< of the graphics system, or NULL. Kept with a reference only.
    enum VIDEO_PROCESSOR_LAYOUT layout; ///< the same for all add-ons, like the depth
    unsigned int bit_depth;
    unsigned int index; ///< number of add-ons that process the pictures before this one
    struct VIDEO_PROCESSOR_FORMAT decoded; ///< the pictures in memory
    struct VIDEO_PROCESSOR_FORMAT input; ///< the textures, as the previous add-on leaves them
    struct VIDEO_PROCESSOR_DISPLAY display;
  } VIDEO_PROCESSOR_STREAM;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The pictures to render.
  typedef struct VIDEO_PROCESSOR_OUTPUT
  {
    struct VIDEO_PROCESSOR_FORMAT format;
    /// Decoded pictures to submit before the first output is shown, fewer when a
    /// hardware decoder cannot spare them
    unsigned int prefetch;
  } VIDEO_PROCESSOR_OUTPUT;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief The compressed data of a decoded picture.
  typedef struct VIDEO_PROCESSOR_PACKET
  {
    const uint8_t* data;
    size_t size;
    double pts; ///< in microseconds, or STREAM_NOPTS_VALUE
  } VIDEO_PROCESSOR_PACKET;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief A decoded picture in memory.
  typedef struct VIDEO_PROCESSOR_PICTURE
  {
    uint64_t id; ///< increases with each picture
    double pts; ///< in microseconds, or STREAM_NOPTS_VALUE
    struct
    {
      const uint8_t* data; ///< NULL when the CPU cannot read it
      int stride;
      int dma_fd; ///< DMA-BUF owned by Kodi, or -1
      unsigned int dma_offset;
      uint64_t dma_modifier;
    } planes[3];
    unsigned int max_cll; ///< of this picture, 0 when unknown
    unsigned int max_fall;
  } VIDEO_PROCESSOR_PICTURE;

  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief A picture on the GPU.
  typedef struct VIDEO_PROCESSOR_TEXTURES
  {
    uint64_t id; ///< of the decoded picture at or before it
    double pts;
    uintptr_t planes[3]; ///< as VIDEO_PROCESSOR_GRAPHICS says, with UV in red and green
    float scale; ///< brings the sampled values to 0..1
    unsigned int max_cll; ///< of the decoded picture, 0 when unknown
    unsigned int max_fall;
  } VIDEO_PROCESSOR_TEXTURES;

  struct AddonInstance_VideoProcessor;
  typedef struct KodiToAddonFuncTable_VideoProcessor /* internal */
  {
    KODI_HANDLE addonInstance;
    bool(__cdecl* open)(const struct AddonInstance_VideoProcessor* instance,
                        const struct VIDEO_PROCESSOR_STREAM* stream,
                        struct VIDEO_PROCESSOR_OUTPUT* output);
    void(__cdecl* reset)(const struct AddonInstance_VideoProcessor* instance);
    bool(__cdecl* decode)(const struct AddonInstance_VideoProcessor* instance,
                          const struct VIDEO_PROCESSOR_PACKET* packet);
    bool(__cdecl* submit)(const struct AddonInstance_VideoProcessor* instance,
                          const struct VIDEO_PROCESSOR_PICTURE* picture);
    bool(__cdecl* render)(const struct AddonInstance_VideoProcessor* instance,
                          const struct VIDEO_PROCESSOR_TEXTURES* current,
                          const struct VIDEO_PROCESSOR_TEXTURES* next,
                          double position,
                          struct VIDEO_PROCESSOR_TEXTURES* output);
    void(__cdecl* release_graphics)(const struct AddonInstance_VideoProcessor* instance);
  } KodiToAddonFuncTable_VideoProcessor;

  typedef struct AddonToKodiFuncTable_VideoProcessor /* internal */
  {
    KODI_HANDLE kodiInstance;
    double(__cdecl* get_display_fps)(KODI_HANDLE kodiInstance,
                                     const struct VIDEO_PROCESSOR_OUTPUT* output);
    void(__cdecl* release_picture)(KODI_HANDLE kodiInstance, uint64_t id);
  } AddonToKodiFuncTable_VideoProcessor;

  typedef struct AddonInstance_VideoProcessor /* internal */
  {
    struct AddonToKodiFuncTable_VideoProcessor* toKodi;
    struct KodiToAddonFuncTable_VideoProcessor* toAddon;
  } AddonInstance_VideoProcessor;

#ifdef __cplusplus
} /* extern "C" */
#endif /* __cplusplus */

#endif /* !C_API_ADDONINSTANCE_VIDEO_PROCESSOR_H */
