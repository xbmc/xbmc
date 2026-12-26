/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/binary-addons/AddonInstanceHandler.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/video_processor.h"

#include <cstdint>
#include <memory>

/*!
 * \brief A video processing add-on opened for one format.
 */
class CAddonVideoProcessor : public ADDON::IAddonInstanceHandler
{
public:
  /*!
   * \brief Open the add-on selected in the settings.
   * \return nullptr when it is not available or does not process this stream
   */
  static std::shared_ptr<CAddonVideoProcessor> Create(const VIDEO_PROCESSOR_STREAM& stream);

  CAddonVideoProcessor(const ADDON::AddonInfoPtr& addonInfo, const VIDEO_PROCESSOR_STREAM& stream);
  ~CAddonVideoProcessor() override;

  const VIDEO_PROCESSOR_STREAM& GetStream() const { return m_stream; }
  const VIDEO_PROCESSOR_OUTPUT& GetOutput() const { return m_output; }

  // decoder thread
  void Reset() { m_toAddon.reset(&m_instance); }
  void Submit(const VIDEO_PROCESSOR_PICTURE& picture) { m_toAddon.submit(&m_instance, &picture); }

  // render thread
  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              uintptr_t (&output)[3]);
  void ReleaseGraphics() { m_toAddon.release_graphics(&m_instance); }

private:
  bool Open();

  const VIDEO_PROCESSOR_STREAM m_stream;
  VIDEO_PROCESSOR_OUTPUT m_output;
  KodiToAddonFuncTable_VideoProcessor m_toAddon{};
  AddonInstance_VideoProcessor m_instance{&m_toAddon};
};
