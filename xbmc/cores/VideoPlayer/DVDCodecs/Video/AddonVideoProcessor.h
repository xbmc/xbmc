/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoProcessorChain.h"
#include "addons/binary-addons/AddonInstanceHandler.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/video_processor.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

/*!
 * \brief The video processing add-ons opened for one format.
 */
class CAddonVideoProcessor
{
public:
  //! \return The enabled add-ons, the first one of the settings first
  static std::vector<ADDON::AddonInfoPtr> GetEnabled();

  /*!
   * \brief Open the enabled add-ons that process this stream.
   * \return nullptr when none does
   */
  static std::shared_ptr<CAddonVideoProcessor> Create(const VIDEO_PROCESSOR_STREAM& stream);

  explicit CAddonVideoProcessor(const VIDEO_PROCESSOR_STREAM& stream);

  //! \brief The stream without the input, which differs between the add-ons
  const VIDEO_PROCESSOR_STREAM& GetStream() const { return m_stream; }
  //! \brief Of the last add-on, with the prefetch that any of them needs
  const VIDEO_PROCESSOR_OUTPUT& GetOutput() const { return m_output; }

  // decoder thread
  void Reset();
  bool Decode(const VIDEO_PROCESSOR_PACKET& packet);
  //! \param source Keeps the memory of the picture valid
  void Submit(const VIDEO_PROCESSOR_PICTURE& picture, const std::shared_ptr<const void>& source);

  // render thread
  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              VIDEO_PROCESSOR_TEXTURES& output)
  {
    return !m_deviceLost && m_chain.Render(current, next, position, output);
  }
  void ReleaseGraphics();
  //! \brief The device of the stream is not the one of the renderer anymore
  void SetDeviceLost() { m_deviceLost = true; }

  // any thread
  //! \return true when the add-ons have to be opened again
  bool IsDeviceLost() const { return m_deviceLost; }

private:
  class CInstance : public ADDON::IAddonInstanceHandler
  {
  public:
    explicit CInstance(const ADDON::AddonInfoPtr& addonInfo);
    ~CInstance() override;

    bool Open(const VIDEO_PROCESSOR_STREAM& stream, VIDEO_PROCESSOR_OUTPUT& output);
    const AddonInstance_VideoProcessor& Get() const { return m_instance; }
    void Reset() { m_toAddon.reset(&m_instance); }
    bool Decode(const VIDEO_PROCESSOR_PACKET& packet)
    {
      return m_toAddon.decode(&m_instance, &packet);
    }
    void Submit(const VIDEO_PROCESSOR_PICTURE& picture, std::shared_ptr<const void> source);
    void ReleaseGraphics() { m_toAddon.release_graphics(&m_instance); }

  private:
    static double GetDisplayFps(KODI_HANDLE instance, const VIDEO_PROCESSOR_OUTPUT* output);
    static void ReleasePicture(KODI_HANDLE instance, uint64_t id);

    std::mutex m_keptMutex;
    std::map<uint64_t, std::shared_ptr<const void>> m_kept; //!< pictures that it still reads
    KodiToAddonFuncTable_VideoProcessor m_toAddon{};
    AddonToKodiFuncTable_VideoProcessor m_toKodi{this, GetDisplayFps, ReleasePicture};
    AddonInstance_VideoProcessor m_instance{&m_toKodi, &m_toAddon};
  };

  void Open(const ADDON::AddonInfoPtr& info);

  const VIDEO_PROCESSOR_STREAM m_stream;
  VIDEO_PROCESSOR_OUTPUT m_output;
  std::vector<std::unique_ptr<CInstance>> m_instances;
  CVideoProcessorChain m_chain;
  std::atomic<bool> m_deviceLost{false};
};
