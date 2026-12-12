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
  AUTO = 0, //!< driver default, except while Kodi renders limited range itself
  FULL = 1, //!< driver passes the pixels through untouched
  LIMITED = 2, //!< driver compresses 0-255 to 16-235
};

class CWinSystemGbm : public CWinSystemBase, public ISettingCallback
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

  bool UseLimitedColor() override;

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
  CHDRCapabilities GetDisplayHDRCapabilities() const override;

  // holding the returned reference defers video plane teardown until it is released
  std::shared_ptr<CVideoLayerBridge> GetVideoLayerBridge() const { return m_videoLayerBridge; }
  void RegisterVideoLayerBridge(std::shared_ptr<CVideoLayerBridge> bridge)
  {
    m_videoLayerBridge = std::move(bridge);
  };

  CGBMUtils::CGBMDevice& GetGBMDevice() const { return m_GBM->GetDevice(); }
  std::shared_ptr<CDRMUtils> GetDrm() const { return m_DRM; }

  std::vector<std::string> GetConnectedOutputs() override;

protected:
  void OnLostDevice();
  void OnResetDisplay();

  std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) override;

  std::shared_ptr<CDRMUtils> m_DRM;
  std::unique_ptr<CGBMUtils> m_GBM;
  std::shared_ptr<CVideoLayerBridge> m_videoLayerBridge;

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

  BroadcastRgb GetBroadcastRgb() const;
  //! Kodi renders limited range itself. Not for Direct to plane video with "Broadcast RGB" on
  //! Auto: Kodi does not convert that video plane, so the driver has to handle both planes alike
  bool IsKodiLimitedRange() const;
  //! Move a "videoscreen.colorrange" saved by an earlier build to the settings that replace it
  void MigrateColorRangeSetting();

  std::atomic<int> m_broadcastRgb{static_cast<int>(BroadcastRgb::AUTO)};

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
