/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoLayerBridge.h"
#include "drm/DRMObject.h"
#include "drm/DRMUtils.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/ISettingsHandler.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "utils/DisplayInfo.h"
#include "windowing/WinSystem.h"

#include "platform/linux/input/LibInputHandler.h"

#include <atomic>
#include <memory>
#include <optional>
#include <utility>

#include <gbm.h>

class IDispResource;

namespace KODI
{
namespace UTILS
{
class CDisplayInfo;
}
namespace WINDOWING
{
namespace GBM
{

//! Value of the DRM connector property "Broadcast RGB". This only controls what the driver does
//! to the pixels it is given. Whether Kodi itself renders limited range (16-235) is the separate
//! "videoscreen.limitedrange" setting.
enum class BroadcastRgb
{
  AUTO = 0, //!< driver default, unless limited range is enabled
  FULL = 1, //!< driver passes the pixels through untouched
  LIMITED = 2, //!< driver compresses 0-255 to 16-235
};

class CWinSystemGbm : public CWinSystemBase, public ISettingCallback, public ISettingsHandler
{
public:
  CWinSystemGbm();
  ~CWinSystemGbm() override;

  const std::string GetName() override;

  bool InitWindowSystem() override;
  bool DestroyWindowSystem() override;

  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override;
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override;

  void FlipPage(bool rendered, bool videoLayer, bool async);

  bool CanDoWindowed() override { return false; }
  void UpdateResolutions() override;

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingsLoaded() override;

  bool UseLimitedColor() override;
  //! Set by the renderer that scans video out on its own plane, for as long as it exists
  void SetDirectToPlaneActive(bool active);

  bool Hide() override;
  bool Show(bool raise = true) override;
  void Register(IDispResource* resource) override;
  void Unregister(IDispResource* resource) override;

  bool SetVideoOutput(const VideoPicture* videoPicture) override;

  void SetColorimetry(const VideoPicture* videoPicture) override;
  KODI::UTILS::Colorimetry GetColorimetry() const override { return m_colorimetry; }
  KODI::UTILS::Eotf GetEotf() const override { return m_eotf; }
  bool SetHDR(const VideoPicture* videoPicture) override;
  bool RefreshHDRLightMetadata(const VideoPicture* videoPicture) override;
  bool SupportsLiveHDRMetadata() const override;
  bool IsHDRDisplay() override;
  bool SupportsGuiCompositing() const override { return true; }
  CHDRCapabilities GetDisplayHDRCapabilities() const override;

  // holding the returned reference defers video plane teardown until it is released
  std::shared_ptr<CVideoLayerBridge> GetVideoLayerBridge() const { return m_videoLayerBridge; }
  void RegisterVideoLayerBridge(std::shared_ptr<CVideoLayerBridge> bridge)
  {
    m_videoLayerBridge = std::move(bridge);
  };

  float GetDisplayLatency() override;
  float GetFrameLatencyAdjustment() override;

  CGBMUtils::CGBMDevice& GetGBMDevice() const { return m_GBM->GetDevice(); }
  std::shared_ptr<CDRMUtils> GetDrm() const { return m_DRM; }

  std::vector<std::string> GetConnectedOutputs() override;

protected:
  /*!
   * \brief Tear down a video layer bridge nobody holds any more without waiting for FlipPage:
   * queue the video plane off and give the planes back to the gui. The bridge is freed after
   * the next commit.
   */
  void ReleaseUnheldVideoLayerBridge();

  void OnLostDevice();
  void OnResetDisplay();

  std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) override;

  std::shared_ptr<CDRMUtils> m_DRM;
  std::unique_ptr<CGBMUtils> m_GBM;
  std::shared_ptr<CVideoLayerBridge> m_videoLayerBridge;
  std::shared_ptr<CVideoLayerBridge> m_releasedVideoLayerBridge;

  CCriticalSection m_resourceSection;
  std::vector<IDispResource*> m_resources;

  bool m_dispReset = false;
  XbmcThreads::EndTime<> m_dispResetTimer;
  std::unique_ptr<CLibInputHandler> m_libinput;

private:
  void UpdateContentType();
  void ResetContentType();
  static void ApplyLimitGuiSize(void* userptr);
  static void ApplyBroadcastRgbSetting(void* userptr);

  KODI::MESSAGING::ThreadMessageCallback m_limitGuiSizeCallback{ApplyLimitGuiSize, this};
  KODI::MESSAGING::ThreadMessageCallback m_broadcastRgbCallback{ApplyBroadcastRgbSetting, this};

  void ApplyBroadcastRange(bool retry = false);
  void RetryBroadcastRange();
  //! Put "Broadcast RGB" back to what it was before Kodi first set it
  void RestoreBroadcastRange();
  void ReturnPlanesToGui();

  BroadcastRgb GetBroadcastRgb() const;
  //! True if the connector has a "Broadcast RGB" property that can be written
  bool CanSetBroadcastRgb() const;
  //! Kodi is meant to render limited range itself
  bool IsKodiLimitedRange() const;
  //! Limited range is enabled, but the driver compresses instead of Kodi: with "Broadcast RGB" on
  //! Auto while Direct to plane is the chosen PRIME render method or a video still uses it. Kodi
  //! does not convert that video plane, so the driver has to handle both planes alike, which needs
  //! a writable "Broadcast RGB"
  bool IsDriverLimitedForDirectToPlane() const;
  //! Move a "videoscreen.colorrange" saved by an earlier build to the settings that replace it.
  //! A saved "Limited" is kept while the display cannot take it as "Broadcast RGB"
  void MigrateColorRangeSetting();
  //! Drop a kept "videoscreen.colorrange" once the user changes a setting that replaces it
  void EndColorRangeMigration();

  std::atomic<int> m_broadcastRgb{static_cast<int>(BroadcastRgb::AUTO)};
  std::optional<uint64_t> m_originalBroadcastRgb;

  std::atomic<bool> m_directToPlaneActive{false};

  bool m_migratingColorRange{false};

  bool m_broadcastRangeQueued{false};
  uint64_t m_broadcastRangeTarget{0};
  int m_broadcastRangeRetries{0};

  std::shared_ptr<CDRMPropertyBlob> m_hdrBlob;
  KODI::UTILS::Eotf m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
  KODI::UTILS::Colorimetry m_colorimetry = KODI::UTILS::Colorimetry::DEFAULT;
  std::optional<uint64_t> m_contentTypeRequested;
  int m_contentTypeAttempts = 0;

  std::unique_ptr<UTILS::CDisplayInfo> m_info;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
