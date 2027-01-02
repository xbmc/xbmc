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
/// composition. One instance is created for each format of a video stream, and
/// another one when the graphics device is replaced.
///
/// The enabled add-ons are asked in turn, and those whose @ref Open returns true
/// form a chain: @ref Render gets the pictures that the add-on before it has
/// rendered. @ref Decode and @ref Submit give the decoded pictures to all of
/// them, for analysis ahead of time. An add-on that shows these instead of its
/// textures has to be the first one. One add-on of a chain can change the rate.
///
/// @ref Render and @ref ReleaseGraphics are called on the render thread, where
/// the add-on restores the graphics state that it changes, and the others on the
/// decoder thread.
///
class ATTR_DLL_LOCAL CInstanceVideoProcessor : public IAddonInstance
{
public:
  explicit CInstanceVideoProcessor(const IInstanceInfo& instance) : IAddonInstance(instance)
  {
    KODI_ADDON_INSTANCE_STRUCT* kodi = instance;
    m_toKodi = kodi->videoprocessor->toKodi;
    kodi->hdl = this;
    kodi->videoprocessor->toAddon->addonInstance = this;
    kodi->videoprocessor->toAddon->open = ADDON_Open;
    kodi->videoprocessor->toAddon->reset = ADDON_Reset;
    kodi->videoprocessor->toAddon->decode = ADDON_Decode;
    kodi->videoprocessor->toAddon->submit = ADDON_Submit;
    kodi->videoprocessor->toAddon->render = ADDON_Render;
    kodi->videoprocessor->toAddon->release_graphics = ADDON_ReleaseGraphics;
  }

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Decide whether the stream is processed, and how.
  ///
  /// @param[in] stream The pictures to process
  /// @param[in,out] output The pictures to render, the same as the input on
  ///                       entry. Kodi sets up the display for those of the last
  ///                       add-on. The rate has to stay when it is unknown, and
  ///                       when it already differs from the decoded pictures.
  /// @return false to leave the pictures as they are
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
  /// @brief The compressed data of a decoded picture, in decoding order.
  ///
  /// Only needed for metadata that Kodi does not provide, or to catch up when the
  /// decoder is too slow for the stream. Not called in trick play, nor for the
  /// pictures that the decoder already has when the add-on is opened.
  ///
  /// @param[in] packet The memory is valid during the call only
  /// @return false to skip the picture, which no other one may refer to
  ///
  virtual bool Decode(const VIDEO_PROCESSOR_PACKET& packet) { return true; }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief A new decoded picture, ahead of its presentation.
  ///
  /// Only needed for work outside of the GPU or longer than a refresh, such as
  /// inference on a neural engine. @ref Render may be called before it is done.
  ///
  /// @param[in] picture Its memory is valid during the call, or longer as below
  /// @return true to keep the memory unchanged until @ref ReleasePicture. Keep
  ///         few pictures: a hardware decoder has a fixed number, and DXVA starts
  ///         over when none is left.
  ///
  virtual bool Submit(const VIDEO_PROCESSOR_PICTURE& picture) { return false; }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Render one output picture.
  ///
  /// @param[in] current The input picture at or before the output picture
  /// @param[in] next The one after it when this add-on changes the rate, or
  ///                 nullptr at a discontinuity and in trick play
  /// @param[in] position From 0 at the current picture to 1 at the next one
  /// @param[in,out] output The planes have to be set, to textures for the planes
  ///                       of the source layout, of any size, with values as
  ///                       0..1. They stay unchanged until the second next call,
  ///                       or the next one when this add-on changes the rate.
  /// @return false to leave the current picture as it is, or the next one at
  ///         position 1. When the output has another format, Kodi then shows the
  ///         decoded picture, which it cannot do when the output is PQ and the
  ///         source is not, or when the output has another 3D layout.
  ///
  virtual bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
                      const VIDEO_PROCESSOR_TEXTURES* next,
                      double position,
                      VIDEO_PROCESSOR_TEXTURES& output) = 0;
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief Delete all graphics objects. @ref Render may be called again later.
  ///
  virtual void ReleaseGraphics() {}
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief **Callback to Kodi Function**\n
  /// The refresh rate that Kodi would set for an output, for use in @ref Open.
  ///
  /// It follows the capabilities of the display and the settings of the user.
  ///
  double GetDisplayFps(const VIDEO_PROCESSOR_OUTPUT& output) const
  {
    return m_toKodi->get_display_fps(m_toKodi->kodiInstance, &output);
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_addon_videoprocessor
  /// @brief **Callback to Kodi Function**\n
  /// Give back a picture that @ref Submit kept, from any thread.
  ///
  void ReleasePicture(uint64_t id) const { m_toKodi->release_picture(m_toKodi->kodiInstance, id); }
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

  static bool ADDON_Decode(const AddonInstance_VideoProcessor* instance,
                           const VIDEO_PROCESSOR_PACKET* packet)
  {
    return Get(instance).Decode(*packet);
  }

  static bool ADDON_Submit(const AddonInstance_VideoProcessor* instance,
                           const VIDEO_PROCESSOR_PICTURE* picture)
  {
    return Get(instance).Submit(*picture);
  }

  static bool ADDON_Render(const AddonInstance_VideoProcessor* instance,
                           const VIDEO_PROCESSOR_TEXTURES* current,
                           const VIDEO_PROCESSOR_TEXTURES* next,
                           double position,
                           VIDEO_PROCESSOR_TEXTURES* output)
  {
    return Get(instance).Render(*current, next, position, *output);
  }

  static void ADDON_ReleaseGraphics(const AddonInstance_VideoProcessor* instance)
  {
    Get(instance).ReleaseGraphics();
  }

  const AddonToKodiFuncTable_VideoProcessor* m_toKodi;
};

} /* namespace addon */
} /* namespace kodi */

#endif /* __cplusplus */
