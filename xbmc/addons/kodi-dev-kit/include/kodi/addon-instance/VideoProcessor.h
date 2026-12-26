/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "../AddonBase.h"
#include "../c-api/addon-instance/video_processor.h"

#ifdef __cplusplus

namespace kodi
{
namespace addon
{

//==============================================================================
/// @addtogroup cpp_kodi_addon_videoprocessor
/// @brief @cpp_class{ kodi::addon::CInstanceVideoProcessor }
/// **Video processor add-on instance**\n
/// Processes decoded video before it is shown, for example to interpolate
/// motion, to upscale or to map HDR to the display. The add-on needs
/// `kodi.videoprocessor` as extension point in its `addon.xml`.
///
/// Kodi keeps decoding, timestamps, A/V sync, the conversion to RGB and
/// composition. One instance is created for each format of a video stream.
/// @ref Open, @ref Reset and @ref Submit are called on the decoder thread,
/// @ref Render and @ref ReleaseGraphics on the render thread, where the add-on
/// restores the graphics state that it changes.
///
class ATTR_DLL_LOCAL CInstanceVideoProcessor : public IAddonInstance
{
public:
  explicit CInstanceVideoProcessor(const IInstanceInfo& instance) : IAddonInstance(instance)
  {
    KODI_ADDON_INSTANCE_STRUCT* kodi = instance;
    kodi->hdl = this;
    kodi->videoprocessor->toAddon->addonInstance = this;
    kodi->videoprocessor->toAddon->open = ADDON_Open;
    kodi->videoprocessor->toAddon->reset = ADDON_Reset;
    kodi->videoprocessor->toAddon->submit = ADDON_Submit;
    kodi->videoprocessor->toAddon->render = ADDON_Render;
    kodi->videoprocessor->toAddon->release_graphics = ADDON_ReleaseGraphics;
  }

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Decide whether the stream is processed, and how.
  ///
  /// @param[in] stream The source pictures
  /// @param[in,out] output The pictures to render, the same as the source on
  ///                       entry. Kodi sets up the display for them.
  /// @return false to leave this stream unprocessed
  ///
  virtual bool Open(const VIDEO_PROCESSOR_STREAM& stream, VIDEO_PROCESSOR_OUTPUT& output) = 0;
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Forget the previous pictures, after a seek for example.
  ///
  virtual void Reset() {}
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief A new source picture, ahead of its presentation.
  ///
  /// Only needed for work outside of the GPU or longer than a refresh, such as
  /// inference on a neural engine. @ref Render may be called before it is done.
  ///
  /// @param[in] picture The memory is valid during the call only
  ///
  virtual void Submit(const VIDEO_PROCESSOR_PICTURE& picture) {}
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Render one output picture.
  ///
  /// @param[in] current The source picture at or before the output picture
  /// @param[in] next The one after it when the output rate differs from the
  ///                 source, or nullptr at a discontinuity and in trick play
  /// @param[in] position 0 at the current picture, towards 1 at the next one
  /// @param[out] output Textures for the planes of the source layout,
  ///                    of any size, with values as 0..1, until the next call
  /// @return false to show the current picture unprocessed. Kodi cannot do so when
  ///         the output is PQ and the source is not.
  ///
  virtual bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
                      const VIDEO_PROCESSOR_TEXTURES* next,
                      double position,
                      uintptr_t* output) = 0;
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Delete all graphics objects. @ref Render may be called again later.
  ///
  virtual void ReleaseGraphics() {}
  //----------------------------------------------------------------------------

private:
  static CInstanceVideoProcessor& Get(const AddonInstance_VideoProcessor* instance)
  {
    return *static_cast<CInstanceVideoProcessor*>(instance->toAddon->addonInstance);
  }

  static bool ADDON_Open(const AddonInstance_VideoProcessor* instance,
                         const VIDEO_PROCESSOR_STREAM* stream,
                         VIDEO_PROCESSOR_OUTPUT* output)
  {
    return Get(instance).Open(*stream, *output);
  }

  static void ADDON_Reset(const AddonInstance_VideoProcessor* instance) { Get(instance).Reset(); }

  static void ADDON_Submit(const AddonInstance_VideoProcessor* instance,
                           const VIDEO_PROCESSOR_PICTURE* picture)
  {
    Get(instance).Submit(*picture);
  }

  static bool ADDON_Render(const AddonInstance_VideoProcessor* instance,
                           const VIDEO_PROCESSOR_TEXTURES* current,
                           const VIDEO_PROCESSOR_TEXTURES* next,
                           double position,
                           uintptr_t output[3])
  {
    return Get(instance).Render(*current, next, position, output);
  }

  static void ADDON_ReleaseGraphics(const AddonInstance_VideoProcessor* instance)
  {
    Get(instance).ReleaseGraphics();
  }
};

} /* namespace addon */
} /* namespace kodi */

#endif /* __cplusplus */
