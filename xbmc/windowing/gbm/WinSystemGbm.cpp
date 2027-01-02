/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbm.h"

#include "GBMDPMSSupport.h"
#include "OptionalsReg.h"
#include "ServiceBroker.h"
#include "VideoSyncGbm.h"
#include "cores/VideoPlayer/VideoReferenceClock.h"
#include "drm/DRMAtomic.h"
#include "drm/DRMCrtc.h"
#include "drm/DRMLegacy.h"
#include "drm/OffScreenModeSetting.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "utils/DRMHelpers.h"
#include "utils/DisplayInfo.h"
#include "utils/HDRUtils.h"
#include "utils/Map.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <chrono>
#include <mutex>
#include <string.h>

#include <xf86drm.h>

#ifndef HAVE_HDR_OUTPUT_METADATA
// HDR structs is copied from linux include/linux/hdmi.h
struct hdr_metadata_infoframe
{
  uint8_t eotf;
  uint8_t metadata_type;
  struct
  {
    uint16_t x, y;
  } display_primaries[3];
  struct
  {
    uint16_t x, y;
  } white_point;
  uint16_t max_display_mastering_luminance;
  uint16_t min_display_mastering_luminance;
  uint16_t max_cll;
  uint16_t max_fall;
};
struct hdr_output_metadata
{
  uint32_t metadata_type;
  union
  {
    struct hdr_metadata_infoframe hdmi_metadata_type1;
  };
};
#endif

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

namespace
{
constexpr int maxVblankAgeInRefreshes = 5;

std::chrono::nanoseconds RefreshPeriod(float refresh)
{
  if (!(refresh > 0.0f))
    return 0ns;

  const std::chrono::duration<double> period{1.0 / static_cast<double>(refresh)};
  if (period > std::chrono::nanoseconds::max() / maxVblankAgeInRefreshes)
    return 0ns;

  return std::chrono::duration_cast<std::chrono::nanoseconds>(period);
}

constexpr const char* BROADCAST_RGB = "Broadcast RGB";
constexpr const char* BROADCAST_RGB_AUTOMATIC = "Automatic";
constexpr const char* BROADCAST_RGB_FULL = "Full";
constexpr const char* BROADCAST_RGB_LIMITED = "Limited 16:235";

// These map to the definitions in the linux kernel
// drivers/gpu/drm/drm_connector.c

constexpr auto ColorimetryMap = make_map<KODI::UTILS::Colorimetry, std::string_view>({
    {KODI::UTILS::Colorimetry::DEFAULT, "Default"},
    {KODI::UTILS::Colorimetry::SMPTE_170M_YCC, "SMPTE_170M_YCC"},
    {KODI::UTILS::Colorimetry::BT709_YCC, "BT709_YCC"},
    {KODI::UTILS::Colorimetry::XVYCC_601, "XVYCC_601"},
    {KODI::UTILS::Colorimetry::XVYCC_709, "XVYCC_709"},
    {KODI::UTILS::Colorimetry::SYCC_601, "SYCC_601"},
    {KODI::UTILS::Colorimetry::OPYCC_601, "opYCC_601"},
    {KODI::UTILS::Colorimetry::OPRGB, "opRGB"},
    {KODI::UTILS::Colorimetry::BT2020_CYCC, "BT2020_CYCC"},
    {KODI::UTILS::Colorimetry::BT2020_RGB, "BT2020_RGB"},
    {KODI::UTILS::Colorimetry::BT2020_YCC, "BT2020_YCC"},
    {KODI::UTILS::Colorimetry::DCI_P3_RGB_D65, "DCI-P3_RGB_D65"},
    {KODI::UTILS::Colorimetry::DCI_P3_RGB_THEATER, "DCI-P3_RGB_Theater"},
    {KODI::UTILS::Colorimetry::RGB_WIDE_FIXED, "RGB_WIDE_FIXED"},
    {KODI::UTILS::Colorimetry::RGB_WIDE_FLOAT, "RGB_WIDE_FLOAT"},
    {KODI::UTILS::Colorimetry::BT601_YCC, "BT601_YCC"},
    {KODI::UTILS::Colorimetry::ST2113_RGB, "Default"},
    {KODI::UTILS::Colorimetry::ICTCP, "Default"},
});

// Builds the static HDR10/HLG metadata blob contents. Shared by SetHDR() and
// RefreshHDRLightMetadata() so both always describe the stream identically.
hdr_output_metadata BuildHDRMetadata(const VideoPicture& videoPicture, KODI::UTILS::Eotf eotf)
{
  hdr_output_metadata hdr_metadata = {};

  hdr_metadata.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  hdr_metadata.hdmi_metadata_type1.eotf = static_cast<uint8_t>(eotf);
  hdr_metadata.hdmi_metadata_type1.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;

  if (!hdr_metadata.hdmi_metadata_type1.eotf)
    return hdr_metadata;

  const AVMasteringDisplayMetadata* mdmd = KODI::UTILS::GetMasteringDisplayMetadata(videoPicture);
  if (mdmd && mdmd->has_primaries)
  {
    // Convert to unsigned 16-bit values in units of 0.00002,
    // where 0x0000 represents zero and 0xC350 represents 1.0000
    for (int i = 0; i < 3; i++)
    {
      hdr_metadata.hdmi_metadata_type1.display_primaries[i].x =
          std::round(av_q2d(mdmd->display_primaries[i][0]) * 50000.0);
      hdr_metadata.hdmi_metadata_type1.display_primaries[i].y =
          std::round(av_q2d(mdmd->display_primaries[i][1]) * 50000.0);

      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - display_primaries[{}].x: {}", __FUNCTION__,
                i, hdr_metadata.hdmi_metadata_type1.display_primaries[i].x);
      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - display_primaries[{}].y: {}", __FUNCTION__,
                i, hdr_metadata.hdmi_metadata_type1.display_primaries[i].y);
    }
    hdr_metadata.hdmi_metadata_type1.white_point.x =
        std::round(av_q2d(mdmd->white_point[0]) * 50000.0);
    hdr_metadata.hdmi_metadata_type1.white_point.y =
        std::round(av_q2d(mdmd->white_point[1]) * 50000.0);

    CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - white_point.x: {}", __FUNCTION__,
              hdr_metadata.hdmi_metadata_type1.white_point.x);
    CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - white_point.y: {}", __FUNCTION__,
              hdr_metadata.hdmi_metadata_type1.white_point.y);
  }
  if (mdmd && mdmd->has_luminance)
  {
    // Convert to unsigned 16-bit value in units of 1 cd/m2,
    // where 0x0001 represents 1 cd/m2 and 0xFFFF represents 65535 cd/m2
    hdr_metadata.hdmi_metadata_type1.max_display_mastering_luminance =
        std::round(av_q2d(mdmd->max_luminance));

    // Convert to unsigned 16-bit value in units of 0.0001 cd/m2,
    // where 0x0001 represents 0.0001 cd/m2 and 0xFFFF represents 6.5535 cd/m2
    hdr_metadata.hdmi_metadata_type1.min_display_mastering_luminance =
        std::round(av_q2d(mdmd->min_luminance) * 10000.0);

    CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_display_mastering_luminance: {}",
              __FUNCTION__, hdr_metadata.hdmi_metadata_type1.max_display_mastering_luminance);
    CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - min_display_mastering_luminance: {}",
              __FUNCTION__, hdr_metadata.hdmi_metadata_type1.min_display_mastering_luminance);
  }

  const AVContentLightMetadata* clmd = KODI::UTILS::GetContentLightMetadata(videoPicture);
  if (clmd)
  {
    hdr_metadata.hdmi_metadata_type1.max_cll = clmd->MaxCLL;
    hdr_metadata.hdmi_metadata_type1.max_fall = clmd->MaxFALL;

    CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_cll: {}", __FUNCTION__,
              hdr_metadata.hdmi_metadata_type1.max_cll);
    CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_fall: {}", __FUNCTION__,
              hdr_metadata.hdmi_metadata_type1.max_fall);
  }

  return hdr_metadata;
}

// How often a content type the kernel refuses is asked for again
constexpr int MAX_CONTENT_TYPE_ATTEMPTS = 3;

constexpr const char* VRR_ENABLED = "VRR_ENABLED";
// How often a variable refresh state the kernel refuses is asked for again
constexpr int MAX_VRR_ATTEMPTS = 3;
} // namespace

CWinSystemGbm::CWinSystemGbm()
  : m_DRM(nullptr),
    m_GBM(std::make_unique<CGBMUtils>()),
    m_libinput(std::make_unique<CLibInputHandler>())
{
  m_dpms = std::make_shared<CGBMDPMSSupport>();
  m_libinput->Start();

  // registered for the lifetime of the object: applying the setting cycles the window system,
  // which would otherwise unregister the callback that is doing the applying
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->RegisterCallback(
      this, {SETTING_VIDEOSCREEN_LIMITGUISIZE, SETTING_VIDEOSCREEN_COLORRANGE});
}

CWinSystemGbm::~CWinSystemGbm()
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->UnregisterCallback(
      this);
}

const std::string CWinSystemGbm::GetName()
{
  const auto* gui = m_DRM->GetGuiPlane();
  const auto* video = m_DRM->GetVideoPlane();

  std::string name = "gbm (";
  if (gui)
    name += DRMHELPERS::FourCCToString(gui->GetFormat());
  if (gui && video)
    name += " / ";
  if (video)
    name += DRMHELPERS::FourCCToString(video->GetFormat());
  name += ")";
  return name;
}

bool CWinSystemGbm::InitWindowSystem()
{
  const char* x11 = getenv("DISPLAY");
  const char* wayland = getenv("WAYLAND_DISPLAY");
  if (x11 || wayland)
  {
    CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - not allowed to run GBM under a window manager",
              __FUNCTION__);
    return false;
  }

  m_DRM = std::make_shared<CDRMAtomic>();

  if (!m_DRM->InitDrm())
  {
    CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize Atomic DRM", __FUNCTION__);
    m_DRM.reset();

    // Legacy DRM is only for drivers with no atomic modesetting support. An
    // atomic-capable driver that failed to init (e.g. no connector ready yet
    // at cold boot) must never be demoted to legacy; go headless instead.
    if (!CDRMAtomic::SupportsAtomicModesetting())
    {
      m_DRM = std::make_shared<CDRMLegacy>();
      if (!m_DRM->InitDrm())
      {
        CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize Legacy DRM", __FUNCTION__);
        m_DRM.reset();
      }
    }

    if (!m_DRM)
    {
      m_DRM = std::make_shared<COffScreenModeSetting>();
      if (!m_DRM->InitDrm())
      {
        CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize off screen DRM",
                  __FUNCTION__);
        m_DRM.reset();
        return false;
      }
    }
  }

  CDRMConnector* connector = m_DRM->GetConnector();
  if (connector)
  {
    std::vector<uint8_t> edid = connector->GetEDID();
    if (!edid.empty())
    {
      m_info = UTILS::CDisplayInfo::Create(edid);
    }
  }

  if (!m_GBM->CreateDevice(m_DRM->GetFileDescriptor()))
  {
    m_GBM.reset();
    m_DRM.reset();
    return false;
  }

  SetColorimetry(nullptr);
  SetHDR(nullptr);

  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  MigrateLimitedRangeSetting();
  if (auto rangeSetting = settings->GetSetting(SETTING_VIDEOSCREEN_COLORRANGE))
  {
    m_colorRange = settings->GetInt(SETTING_VIDEOSCREEN_COLORRANGE);
    rangeSetting->SetVisible(true);
    if (auto legacySetting = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE))
      legacySetting->SetVisible(false);
  }

  auto setting = settings->GetSetting(SETTING_VIDEOSCREEN_LIMITGUISIZE);
  if (setting)
    setting->SetVisible(true);

  SetHDR(nullptr);

  CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - initialized DRM", __FUNCTION__);
  return CWinSystemBase::InitWindowSystem();
}

bool CWinSystemGbm::DestroyWindowSystem()
{
  CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - deinitialized DRM", __FUNCTION__);

  ResetContentType();
  ResetVrr();

  m_libinput.reset();

  return true;
}

void CWinSystemGbm::UpdateResolutions()
{
  RESOLUTION_INFO current = m_DRM->GetCurrentMode();

  auto resolutions = m_DRM->GetModes();
  if (resolutions.empty())
  {
    CDisplaySettings::GetInstance().ClearCustomResolutions();

    CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(current);
    CDisplaySettings::GetInstance().AddResolutionInfo(current);
    CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP) = current;

    CLog::Log(LOGINFO, "Found resolution {}x{} with {}x{}{} @ {:f} Hz", current.iWidth,
              current.iHeight, current.iScreenWidth, current.iScreenHeight,
              current.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", current.fRefreshRate);
  }
  else
  {
    CDisplaySettings::GetInstance().ClearCustomResolutions();

    for (auto& res : resolutions)
    {
      CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(res);
      CDisplaySettings::GetInstance().AddResolutionInfo(res);

      if (current.iScreenWidth == res.iScreenWidth && current.iScreenHeight == res.iScreenHeight &&
          current.iWidth == res.iWidth && current.iHeight == res.iHeight &&
          current.fRefreshRate == res.fRefreshRate && current.dwFlags == res.dwFlags)
      {
        CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP) = res;
      }

      CLog::Log(LOGINFO, "Found resolution {}x{} with {}x{}{} @ {:f} Hz", res.iWidth, res.iHeight,
                res.iScreenWidth, res.iScreenHeight,
                res.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", res.fRefreshRate);
    }
  }

  CDisplaySettings::GetInstance().ApplyCalibrations();

  // Ensure that scrubbed calibrations are always saved, otherwise would depend on calibration GUI
  CDisplaySettings::GetInstance().UpdateCalibrations();
}

void CWinSystemGbm::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  if (setting->GetId() == SETTING_VIDEOSCREEN_LIMITGUISIZE)
  {
    // post rather than call: this can run off the main thread (e.g. JSON-RPC), and it runs with
    // the settings lock held, which applying the mode needs on the main thread to write back
    // videoscreen.screenmode
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_limitGuiSizeCallback);
  }
  else if (setting->GetId() == SETTING_VIDEOSCREEN_COLORRANGE)
  {
    m_colorRange = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();

    if (m_migratingColorRange)
      return;

    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_colorRangeCallback);
  }
}

void CWinSystemGbm::ApplyColorRangeSetting(void* userptr)
{
  static_cast<CWinSystemGbm*>(userptr)->ApplyBroadcastRange();
}

ColorRange CWinSystemGbm::GetColorRange() const
{
  const int value = m_colorRange;
  if (value < static_cast<int>(ColorRange::AUTO) || value > static_cast<int>(ColorRange::LIMITED))
    return ColorRange::AUTO;

  return static_cast<ColorRange>(value);
}

void CWinSystemGbm::MigrateLimitedRangeSetting()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  if (!settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE))
    return;

  const auto rangeSetting = settings->GetSetting(SETTING_VIDEOSCREEN_COLORRANGE);
  if (!rangeSetting)
    return;

  // cleared either way, or choosing Auto later would be undone by the next start
  if (rangeSetting->IsDefault())
  {
    CLog::LogF(LOGINFO, "migrating \"use limited colour range\" to the colour range setting");
    m_migratingColorRange = true;
    settings->SetInt(SETTING_VIDEOSCREEN_COLORRANGE, static_cast<int>(ColorRange::LIMITED));
    m_migratingColorRange = false;
  }

  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, false);
}

void CWinSystemGbm::ApplyBroadcastRange(bool retry)
{
  if (!retry)
    m_broadcastRangeRetries = 0;

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty(BROADCAST_RGB))
    return;

  if (connector->IsPropertyImmutable(BROADCAST_RGB).value_or(false))
    return;

  const char* targetName = BROADCAST_RGB_AUTOMATIC;
  switch (GetColorRange())
  {
    case ColorRange::FULL:
      targetName = BROADCAST_RGB_FULL;
      break;
    case ColorRange::LIMITED:
      targetName = BROADCAST_RGB_LIMITED;
      break;
    case ColorRange::AUTO:
      break;
  }

  const auto target = connector->GetPropertyEnumValue(BROADCAST_RGB, targetName);
  if (!target)
    return;

  // always queue it, to replace a pending value that is not committed yet
  if (!drm->AddProperty(connector, BROADCAST_RGB, *target))
    return;

  m_broadcastRangeQueued = true;
  m_broadcastRangeTarget = *target;

  CLog::LogF(LOGDEBUG, "queued connector \"{}\" = \"{}\"", BROADCAST_RGB, targetName);

  const auto current = connector->GetPropertyValue(BROADCAST_RGB);
  if (!current || *current != *target)
    drm->RequestModeset();
}

void CWinSystemGbm::RetryBroadcastRange()
{
  if (!m_broadcastRangeQueued)
    return;

  m_broadcastRangeQueued = false;

  const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || connector->GetPropertyValue(BROADCAST_RGB) == m_broadcastRangeTarget)
    return;

  // a rejected commit drops the queued property and the modeset request, so queue them again
  if (m_broadcastRangeRetries++ >= 1)
  {
    CLog::LogF(LOGWARNING, "connector \"{}\" could not be committed", BROADCAST_RGB);
    return;
  }

  ApplyBroadcastRange(true);
}

void CWinSystemGbm::UpdateDriverLimitedRange()
{
  bool limited = false;

  if (const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr)
  {
    const auto current = connector->GetPropertyValue(BROADCAST_RGB);
    const auto limitedValue = connector->GetPropertyEnumValue(BROADCAST_RGB, BROADCAST_RGB_LIMITED);
    limited = current && limitedValue && *current == *limitedValue;
  }

  m_driverLimitedRange = limited;
}

void CWinSystemGbm::ApplyLimitGuiSize(void* userptr)
{
  auto* winSystem = static_cast<CWinSystemGbm*>(userptr);

  // the limit is applied as the mode list is built, so the list has to be rebuilt and the
  // current mode re-applied for the GUI to be recreated at the new size
  CDisplaySettings& displaySettings = CDisplaySettings::GetInstance();
  const RESOLUTION_INFO desktop = displaySettings.GetResolutionInfo(RES_DESKTOP);
  winSystem->UpdateResolutions();

  // UpdateResolutions() makes the current mode the desktop mode, which during playback is the
  // mode chosen for the video rather than the one to return to when it stops
  for (size_t i = RES_CUSTOM; i < displaySettings.ResolutionInfoSize(); ++i)
  {
    const RESOLUTION_INFO& res = displaySettings.GetResolutionInfo(i);
    if (res.iScreenWidth == desktop.iScreenWidth && res.iScreenHeight == desktop.iScreenHeight &&
        res.fRefreshRate == desktop.fRefreshRate && res.dwFlags == desktop.dwFlags)
    {
      displaySettings.GetResolutionInfo(RES_DESKTOP) = res;
      break;
    }
  }

  CGraphicContext& gfx = winSystem->GetGfxContext();
  gfx.SetVideoResolution(gfx.GetVideoResolution(), true);
}

bool CWinSystemGbm::ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop)
{
  return true;
}

bool CWinSystemGbm::SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays)
{
  // Notify other subsystems that we will change resolution
  OnLostDevice();

  if (!m_DRM->SetMode(res))
  {
    CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to set DRM mode", __FUNCTION__);
    return false;
  }

  // keeps the property in the commit of the modeset, and retries it after a rejected commit
  ApplyBroadcastRange();

  struct gbm_bo* bo = nullptr;

  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
    if (!bo)
    {
      CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to lock front buffer", __FUNCTION__);
      return false;
    }
  }

  auto result = m_DRM->SetVideoMode(res, bo);

  // For atomic DRM, SetVideoMode only queues the modeset (m_need_modeset).
  // Commit it now so the kernel CRTC matches the new surface before any
  // subsequent eglSwapBuffers; otherwise mesa logs a spurious
  // EGL_BAD_SURFACE on the next frame while userspace surface and kernel
  // CRTC are out of sync. Legacy DRM already committed in SetVideoMode.
  if (result && std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    FlipPage(true, false, false);

  auto delay =
      std::chrono::milliseconds(CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                                    "videoscreen.delayrefreshchange") *
                                100);
  if (delay > 0ms)
    m_dispResetTimer.Set(delay);

  return result;
}

void CWinSystemGbm::FlipPage(bool rendered, bool videoLayer, bool async)
{
  if (m_videoLayerBridge && !videoLayer)
  {
    // disable video plane when video layer no longer is active
    m_videoLayerBridge->Disable();
  }

  struct gbm_bo* bo = nullptr;

  if (rendered)
  {
    bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
  }

  UpdateContentType();
  UpdateVrr();

  m_DRM->FlipPage(bo, rendered, videoLayer, async);

  // the commit switched its video plane off
  m_releasedVideoLayerBridge.reset();

  UpdateDriverLimitedRange();
  RetryBroadcastRange();

  // !videoLayer alone cannot gate teardown: FlipPage also runs with videoLayer
  // false during a mode switch or renderer swap. use_count reaches 1 only when
  // CRendererDRMPRIME drops its bridge reference, which happens at video stop.
  if (m_videoLayerBridge && !videoLayer && m_videoLayerBridge.use_count() == 1)
  {
    // delete video layer bridge when video layer no longer is active
    m_videoLayerBridge.reset();
    ReturnPlanesToGui();
  }
}

void CWinSystemGbm::ReturnPlanesToGui()
{
  //! @todo unify D2P and single-plane teardown behind one winsystem plane API
  m_DRM->ReleaseVideoPlane();
  auto* gui = m_DRM->GetGuiPlane();
  m_DRM->FindGuiPlane(gui->GetFormat(), gui->GetModifier());
}

void CWinSystemGbm::ReleaseUnheldVideoLayerBridge()
{
  if (!m_videoLayerBridge || m_videoLayerBridge.use_count() != 1)
    return;

  // the framebuffer on screen has to outlive the commit that switches the plane off
  m_videoLayerBridge->Disable();
  m_releasedVideoLayerBridge = std::move(m_videoLayerBridge);
  ReturnPlanesToGui();
}

bool CWinSystemGbm::UseLimitedColor()
{
  // the driver converts while limited is committed, so don't compress a second time
  if (m_driverLimitedRange)
    return false;

  return GetColorRange() == ColorRange::LIMITED;
}

float CWinSystemGbm::GetDisplayLatency()
{
  if (!m_DRM || !m_DRM->GetCrtc())
    return -1.0f;

  const auto period = RefreshPeriod(GetGfxContext().GetFPS());
  if (period == 0ns)
    return -1.0f;

  // A blocking flip waits for scanout. A nonblocking flip queues one more frame.
  constexpr int blockingRefreshes = 1;
  constexpr int nonBlockingRefreshes = 2;
  const int refreshes = m_DRM->IsLastFlipNonBlocking() ? nonBlockingRefreshes : blockingRefreshes;
  return std::chrono::duration<float, std::milli>(refreshes * period).count();
}

float CWinSystemGbm::GetFrameLatencyAdjustment()
{
  const auto* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
  if (!crtc)
    return 0.0f;

  const auto period = RefreshPeriod(GetGfxContext().GetFPS());
  if (period == 0ns)
    return 0.0f;

  uint64_t sequence{0};
  uint64_t vblank{0};
  if (drmCrtcGetSequence(m_DRM->GetFileDescriptor(), crtc->GetCrtcId(), &sequence, &vblank) != 0 ||
      vblank == 0)
    return 0.0f;

  // DRM and steady_clock both use CLOCK_MONOTONIC on Linux.
  const std::chrono::steady_clock::time_point lastVblank{std::chrono::nanoseconds{vblank}};
  const auto elapsed = std::chrono::steady_clock::now() - lastVblank;
  if (elapsed <= 0ns || elapsed >= maxVblankAgeInRefreshes * period)
    return 0.0f;

  // Only the elapsed part of the current refresh shortens the remaining wait.
  return std::chrono::duration<float, std::milli>(elapsed % period).count();
}

bool CWinSystemGbm::Hide()
{
  bool ret = m_DRM->SetActive(false);
  FlipPage(false, false, false);
  return ret;
}

bool CWinSystemGbm::Show(bool raise)
{
  bool ret = m_DRM->SetActive(true);
  FlipPage(false, false, false);
  return ret;
}

void CWinSystemGbm::Register(IDispResource* resource)
{
  std::unique_lock lock(m_resourceSection);
  m_resources.push_back(resource);
}

void CWinSystemGbm::Unregister(IDispResource* resource)
{
  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*>::iterator i = find(m_resources.begin(), m_resources.end(), resource);
  if (i != m_resources.end())
  {
    m_resources.erase(i);
  }
}

void CWinSystemGbm::OnLostDevice()
{
  CLog::Log(LOGDEBUG, "{} - notify display change event", __FUNCTION__);
  m_dispReset = true;

  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*> resources = m_resources;

  for (auto resource : resources)
  {
    if (find(m_resources.begin(), m_resources.end(), resource) == m_resources.end())
      continue;

    resource->OnLostDisplay();
  }
}

void CWinSystemGbm::OnResetDisplay()
{
  CLog::Log(LOGDEBUG, "{} - notify display reset event", __FUNCTION__);

  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*> resources = m_resources;

  for (auto resource : resources)
  {
    if (find(m_resources.begin(), m_resources.end(), resource) == m_resources.end())
      continue;

    resource->OnResetDisplay();
  }
}

std::unique_ptr<CVideoSync> CWinSystemGbm::GetVideoSync(CVideoReferenceClock* clock)
{
  return std::make_unique<CVideoSyncGbm>(clock);
}

std::vector<std::string> CWinSystemGbm::GetConnectedOutputs()
{
  std::vector<std::string> outputs;
  outputs.emplace_back(OUTPUT_NAME_DEFAULT);
  for (const auto& name : m_DRM->GetConnectedConnectorNames())
  {
    outputs.emplace_back(name);
  }
  return outputs;
}

bool CWinSystemGbm::SetVideoOutput(const VideoPicture* videoPicture)
{
  // Base: flip the gui/video plane role for the single shared output
  // plane on GBM. videoPicture set means a video is starting and the
  // output plane should be tracked as the video plane; nullptr means
  // playback ended and the plane reverts to the gui role.
  //
  // Format and modifier come from whichever plane is currently active.
  // EGL backends override this and rebuild the GBM/EGL output surface
  // at the target bit depth before chaining here, so by the time we
  // run the active plane's cached format reflects the post-rebuild
  // surface (e.g. AR30 for 10-bit content).
  CDRMPlane* current = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!current)
    return false;

  return videoPicture ? m_DRM->FindVideoPlane(current->GetFormat(), current->GetModifier())
                      : m_DRM->FindGuiPlane(current->GetFormat(), current->GetModifier());
}

void CWinSystemGbm::SetColorimetry(const VideoPicture* videoPicture)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty("Colorspace"))
    return;

  KODI::UTILS::Colorimetry colorimetry = KODI::UTILS::Colorimetry::DEFAULT;

  if (videoPicture)
    colorimetry = KODI::UTILS::GetColorimetry(*videoPicture);

  m_colorimetry = colorimetry;

  // The DRM Colorspace connector property controls what colorimetry tag the
  // driver transmits in the HDMI AVI InfoFrame (or DisplayPort VSC SDP). The
  // transmitted tag must match the pixel encoding actually on the wire.
  // Kodi scans out to an RGB primary plane (XR24/XR30/AB4H), so we must pick
  // an RGB-variant Colorspace. Signaling YCC while sending RGB causes most
  // DP-to-HDMI bridges (incl. LSPCON) to misinterpret the signal.
  //
  // The CTA-861 standard (used by both HDMI and DisplayPort for colorimetry
  // signaling) defines explicit RGB variants only for wide-gamut spaces
  // (BT.2020_RGB, DCI-P3_RGB). BT.709 RGB and BT.601 RGB are signaled via
  // "Default", with the sink inferring primaries from the transmitted mode
  // (HD resolution -> BT.709, SD resolution -> BT.601).
  KODI::UTILS::Colorimetry scanoutColorimetry;
  switch (colorimetry)
  {
    case KODI::UTILS::Colorimetry::BT2020_YCC:
    case KODI::UTILS::Colorimetry::BT2020_CYCC:
      scanoutColorimetry = KODI::UTILS::Colorimetry::BT2020_RGB;
      break;
    default:
      // BT709_YCC, SMPTE_170M_YCC, and all other YCC variants map to Default,
      // which signals sRGB/BT.709 RGB (HD) or BT.601 RGB (SD) based on the
      // transmitted resolution.
      scanoutColorimetry = KODI::UTILS::Colorimetry::DEFAULT;
      break;
  }

  std::optional<uint64_t> colorspace =
      connector->GetPropertyEnumValue("Colorspace", ColorimetryMap.at(scanoutColorimetry));
  if (colorspace)
  {
    CLog::LogF(LOGDEBUG, "setting connector colorspace to {} (source {})",
               KODI::UTILS::ColorimetryToString(scanoutColorimetry),
               KODI::UTILS::ColorimetryToString(colorimetry));
    drm->AddProperty(connector, "Colorspace", colorspace.value());
    drm->SetActive(true);
  }
}

void CWinSystemGbm::UpdateContentType()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = m_DRM->GetConnector();
  if (!drm || !connector)
    return;

  // A display that is told a game is on screen can switch to its own game
  // mode, which drops the picture processing that delays what it shows
  const char* name = m_lowLatencyPresentation ? "Game" : "No Data";
  const std::optional<uint64_t> contentType = connector->GetPropertyEnumValue("content type", name);
  if (!contentType)
    return;

  // The connector holds what the last successful commit set, so a change the
  // kernel refused is asked for again, a few times
  if (connector->GetPropertyValue("content type") == contentType)
  {
    // An earlier request that never got committed mustn't undo this one
    if (m_contentTypeRequested != contentType)
      drm->AddProperty(connector, "content type", *contentType);
    m_contentTypeRequested = contentType;
    m_contentTypeAttempts = 0;
    return;
  }
  if (contentType != m_contentTypeRequested)
  {
    m_contentTypeRequested = contentType;
    m_contentTypeAttempts = 0;
  }
  if (m_contentTypeAttempts >= MAX_CONTENT_TYPE_ATTEMPTS)
    return;

  ++m_contentTypeAttempts;
  CLog::LogF(LOGDEBUG, "setting connector content type to {}", name);
  drm->AddProperty(connector, "content type", *contentType);
  drm->RequestModeset();
}

void CWinSystemGbm::ResetContentType()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;

  // No frame follows to carry the change, and a display left in its game mode would stay in it
  // for whatever uses it after Kodi
  const std::optional<uint64_t> noData = connector->GetPropertyEnumValue("content type", "No Data");
  if (!noData || connector->GetPropertyValue("content type") == noData)
    return;

  CLog::LogF(LOGDEBUG, "setting connector content type to No Data");
  drm->CommitProperty(connector, "content type", *noData);
}

void CWinSystemGbm::UpdateVrr()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!crtc || !connector || !crtc->SupportsProperty(VRR_ENABLED))
    return;

  const bool wanted = m_lowLatencyPresentation && m_variableRefresh;
  if (wanted && !m_vrrWanted)
  {
    m_vrrCapable = connector->GetPropertyValue("vrr_capable") == 1;
    if (!m_vrrCapable)
      CLog::LogF(LOGINFO, "no variable refresh rate, the display doesn't offer it");
    else if (!GetVrrModeRange())
      CLog::LogF(LOGINFO, "no variable refresh rate, the display gives no range for this mode");
  }
  m_vrrWanted = wanted;

  const auto range = wanted && m_vrrCapable ? GetVrrModeRange() : std::nullopt;
  const uint64_t target = range ? 1 : 0;
  const std::optional<uint64_t> committed = crtc->GetPropertyValue(VRR_ENABLED);

  // The kernel takes VRR_ENABLED whether or not the display can follow, so it only counts with
  // a range for the mode
  const bool active = range && committed == 1;
  if (active != m_vrrActive)
  {
    if (active)
      CLog::LogF(LOGINFO, "variable refresh rate on, {:.0f} to {:.3f} Hz", range->first,
                 range->second);
    else
      CLog::LogF(LOGINFO, "variable refresh rate off");
    m_vrrActive = active;
  }

  // The CRTC holds what the last successful commit set, so a change the kernel refused is asked
  // for again, a few times
  if (committed == target)
  {
    // An earlier request that never got committed mustn't undo this one
    if (m_vrrRequested && m_vrrRequested != target)
      drm->AddProperty(crtc, VRR_ENABLED, target);
    m_vrrRequested = target;
    m_vrrAttempts = 0;
    return;
  }
  if (target != m_vrrRequested)
  {
    m_vrrRequested = target;
    m_vrrAttempts = 0;
  }
  if (m_vrrAttempts >= MAX_VRR_ATTEMPTS)
    return;

  ++m_vrrAttempts;
  CLog::LogF(LOGDEBUG, "setting {} to {}", VRR_ENABLED, target);
  drm->AddProperty(crtc, VRR_ENABLED, target);
}

void CWinSystemGbm::ResetVrr()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  if (!crtc || crtc->GetPropertyValue(VRR_ENABLED).value_or(0) == 0)
    return;

  // No frame follows to carry the change, and what uses the display after Kodi doesn't expect it
  // to follow its frames
  CLog::LogF(LOGDEBUG, "setting {} to 0", VRR_ENABLED);
  drm->CommitProperty(crtc, VRR_ENABLED, 0);
}

std::optional<std::pair<double, double>> CWinSystemGbm::GetVrrModeRange() const
{
  const drmModeModeInfo* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  if (!m_info || !mode || !mode->htotal || !mode->vtotal || mode->vscan > 1 ||
      (mode->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_3D_MASK)))
    return {};

  const auto [minRate, maxRate] = m_info->GetVariableRefreshRange();
  const double refreshRate = mode->clock * 1000.0 / mode->htotal / mode->vtotal;
  if (minRate <= 0 || refreshRate <= minRate || (maxRate > 0 && refreshRate > maxRate))
    return {};

  return std::make_pair(static_cast<double>(minRate), refreshRate);
}

std::optional<std::pair<double, double>> CWinSystemGbm::GetVariableRefreshRange() const
{
  const CDRMCrtc* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
  if (!m_vrrWanted || !m_vrrCapable || !crtc || crtc->GetPropertyValue(VRR_ENABLED) != 1)
    return {};

  return GetVrrModeRange();
}

bool CWinSystemGbm::SetHDR(const VideoPicture* videoPicture)
{
  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  if (!settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY))
    return false;

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector)
    return false;

  if (!videoPicture)
  {
    if (connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    {
      CLog::LogF(LOGDEBUG, "clearing HDR_OUTPUT_METADATA");
      drm->AddProperty(connector, "HDR_OUTPUT_METADATA", 0);
      drm->SetActive(true);

      m_hdrBlob.reset();
    }

    m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
    return false;
  }

  // Only enable HDR for PQ (HDR10/HDR10+/DV) or HLG transfer functions
  if (videoPicture->color_transfer != AVCOL_TRC_SMPTE2084 &&
      videoPicture->color_transfer != AVCOL_TRC_ARIB_STD_B67)
  {
    m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
    return false;
  }

  KODI::UTILS::Eotf eotf = KODI::UTILS::GetEOTF(*videoPicture);
  m_eotf = eotf;

  if (connector->SupportsProperty("HDR_OUTPUT_METADATA") && m_info &&
      m_info->SupportsHDRStaticMetadataType1() && m_info->SupportsEOTF(eotf))
  {
    // Requests that were queued earlier keep the previous blob alive until they are released
    m_hdrBlob.reset();

    if (static_cast<uint8_t>(eotf))
    {
      hdr_output_metadata hdr_metadata = BuildHDRMetadata(*videoPicture, eotf);
      auto blob = std::make_shared<CDRMPropertyBlob>(drm->GetFileDescriptor(), &hdr_metadata,
                                                     sizeof(hdr_metadata));
      if (blob->IsValid())
        m_hdrBlob = std::move(blob);
      else
        CLog::LogF(LOGERROR, "failed to create the HDR_OUTPUT_METADATA blob");
    }

    if (m_hdrBlob)
      drm->AddBlobProperty(connector, "HDR_OUTPUT_METADATA", m_hdrBlob);
    else
      drm->AddProperty(connector, "HDR_OUTPUT_METADATA", 0);
    drm->SetActive(true);
  }

  return m_hdrBlob && m_hdrBlob->IsValid();
}

bool CWinSystemGbm::SupportsLiveHDRMetadata() const
{
  // HDR_OUTPUT_METADATA is only queued through the atomic API. Without a valid blob from
  // SetHDR() a metadata change has to reconfigure, so that SetHDR() gets a chance to retry.
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !m_hdrBlob || !m_hdrBlob->IsValid())
    return false;

  auto connector = drm->GetConnector();
  return connector && connector->SupportsProperty("HDR_OUTPUT_METADATA");
}

bool CWinSystemGbm::RefreshHDRLightMetadata(const VideoPicture* videoPicture)
{
  if (!videoPicture || !m_hdrBlob || !m_hdrBlob->IsValid())
    return false;

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    return false;

  // keep the EOTF negotiated by SetHDR()
  hdr_output_metadata hdr_metadata = BuildHDRMetadata(*videoPicture, m_eotf);
  auto blob = std::make_shared<CDRMPropertyBlob>(drm->GetFileDescriptor(), &hdr_metadata,
                                                 sizeof(hdr_metadata));
  if (!blob->IsValid())
    return false;

  // Deliberately no drm->SetActive(): that forces a modeset (black screen). The property is
  // queued and applied with the next ordinary page flip.
  // The request takes shared ownership of the blob. The superseded blob stays alive for as long
  // as a queued request, including the fallback request, still references its id.
  if (!drm->AddBlobProperty(connector, "HDR_OUTPUT_METADATA", blob))
    return false;

  m_hdrBlob = std::move(blob);

  CLog::LogF(LOGDEBUG,
             "refreshed HDR metadata (max_cll: {}, max_fall: {}, max_lum: {} nits, "
             "min_lum: {:.4f} nits, wp: {:.4f}/{:.4f}, "
             "R: {:.4f}/{:.4f}, G: {:.4f}/{:.4f}, B: {:.4f}/{:.4f})",
             hdr_metadata.hdmi_metadata_type1.max_cll, hdr_metadata.hdmi_metadata_type1.max_fall,
             hdr_metadata.hdmi_metadata_type1.max_display_mastering_luminance,
             hdr_metadata.hdmi_metadata_type1.min_display_mastering_luminance / 10000.0,
             hdr_metadata.hdmi_metadata_type1.white_point.x / 50000.0,
             hdr_metadata.hdmi_metadata_type1.white_point.y / 50000.0,
             hdr_metadata.hdmi_metadata_type1.display_primaries[0].x / 50000.0,
             hdr_metadata.hdmi_metadata_type1.display_primaries[0].y / 50000.0,
             hdr_metadata.hdmi_metadata_type1.display_primaries[1].x / 50000.0,
             hdr_metadata.hdmi_metadata_type1.display_primaries[1].y / 50000.0,
             hdr_metadata.hdmi_metadata_type1.display_primaries[2].x / 50000.0,
             hdr_metadata.hdmi_metadata_type1.display_primaries[2].y / 50000.0);

  return true;
}

bool CWinSystemGbm::IsHDRDisplay()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector)
    return false;

  return connector->SupportsProperty("HDR_OUTPUT_METADATA") && m_info &&
         m_info->SupportsHDRStaticMetadataType1();
}

CHDRCapabilities CWinSystemGbm::GetDisplayHDRCapabilities() const
{
  if (!m_info)
    return {};

  CHDRCapabilities caps;

  if (m_info->SupportsEOTF(UTILS::Eotf::PQ))
    caps.SetHDR10();

  if (m_info->SupportsEOTF(UTILS::Eotf::HLG))
    caps.SetHLG();

  caps.SetMaxLuminance(m_info->GetMaxLuminance());

  return caps;
}
