/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMConnector.h"
#include "DRMCrtc.h"
#include "DRMEncoder.h"
#include "DRMPlane.h"
#include "windowing/Resolution.h"
#include "windowing/gbm/GBMUtils.h"

#include <atomic>
#include <utility>
#include <vector>

#include <gbm.h>
#include <xf86drm.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

constexpr const char* SETTING_VIDEOSCREEN_LIMITGUISIZE = "videoscreen.limitguisize";
constexpr const char* SETTING_VIDEOSCREEN_COLORRANGE = "videoscreen.colorrange";

// https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/
// gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_crtc.c#L683-L692
//
// amdgpu drm driver needs at least 1 primary plane to active when doing a modeset
inline constexpr int QUIRK_NEEDSPRIMARY = 1 << 0;

struct drm_fb
{
  struct gbm_bo* bo = nullptr;
  uint32_t fb_id;
  uint32_t format;
  drm_fb* next = nullptr;
};

struct outputformat
{
  uint32_t drm;
  uint8_t bpp;
  uint8_t alpha;
  bool active;
  std::vector<uint64_t> modifiers;
};

class CDRMUtils
{
public:
  CDRMUtils() = default;
  virtual ~CDRMUtils();
  virtual void FlipPage(struct gbm_bo* bo, bool rendered, bool videoLayer, bool async) {}
  virtual bool SetVideoMode(const RESOLUTION_INFO& res, struct gbm_bo* bo) { return false; }
  virtual bool SetActive(bool active) { return false; }
  virtual void RequestModeset() {}
  virtual bool InitDrm();
  virtual void DestroyDrm();
  virtual bool SupportsFencing() { return false; }

  int GetFileDescriptor() const { return m_fd; }
  int GetRenderNodeFileDescriptor() const { return m_renderFd; }
  const char* GetRenderDevicePath() const { return m_renderDevicePath; }
  CDRMPlane* GetVideoPlane() const { return m_video_plane; }
  CDRMPlane* GetGuiPlane() const { return m_gui_plane; }
  bool IsLastFlipNonBlocking() const
  {
    return m_lastFlipNonBlocking.load(std::memory_order_relaxed);
  }
  CDRMCrtc* GetCrtc() const { return m_crtc; }
  CDRMConnector* GetConnector() const { return m_connector; }
  std::vector<outputformat>& GetOutputFormats() { return m_output_formats; }
  bool FindGuiPlane(uint32_t format, uint64_t modifier);
  bool FindVideoPlane(uint32_t format, uint64_t modifier);
  bool FindVideoAndGuiPlane(uint32_t format, uint64_t modifier, uint64_t width, uint64_t height);
  // FindGuiPlane never releases a D2P video plane reservation; a caller that
  // means "video is over" states it here before revalidating the gui plane.
  void ReleaseVideoPlane() { m_video_plane = nullptr; }

  struct PlaneSelection
  {
    struct Plane
    {
      CDRMPlane* plane{nullptr};
      uint32_t format{0};
      uint64_t modifier{0};
    };
    Plane gui;
    Plane video;
    CDRMCrtc* crtc{nullptr};
    CDRMCrtc* oldCrtc{nullptr};
  };
  PlaneSelection GetPlaneSelection() const;
  //! \brief Undo a plane search, e.g. FindVideoAndGuiPlane; zpos changes stay.
  void RestorePlaneSelection(const PlaneSelection& selection);
  bool HasQuirk(int quirk) const { return m_drm_quirks & quirk; }

  std::vector<std::string> GetConnectedConnectorNames();

  virtual RESOLUTION_INFO GetCurrentMode();
  virtual std::vector<RESOLUTION_INFO> GetModes();
  virtual bool SetMode(const RESOLUTION_INFO& res);

  void SetInFenceFd(int fd) { m_inFenceFd = fd; }
  int TakeOutFenceFd()
  {
    int fd{-1};
    return std::exchange(m_outFenceFd, fd);
  }

  /**
   * @brief Whether the last rendered frame failed to reach the screen. Clears the state.
   */
  bool TakeFlipFailed() { return std::exchange(m_flipFailed, false); }

protected:
  bool OpenDrm(bool needConnector);
  drm_fb* DrmFbGetFromBo(struct gbm_bo* bo, CDRMPlane* opaquePlane = nullptr);

  int m_fd{-1};
  CDRMConnector* m_connector{nullptr};
  CDRMEncoder* m_encoder{nullptr};
  CDRMCrtc* m_crtc{nullptr};
  CDRMCrtc* m_old_crtc{nullptr};
  CDRMCrtc* m_orig_crtc{nullptr};
  CDRMPlane* m_video_plane{nullptr};
  CDRMPlane* m_gui_plane{nullptr};
  drmModeModeInfo* m_mode = nullptr;

  int m_width = 0;
  int m_height = 0;

  int m_inFenceFd{-1};
  int m_outFenceFd{-1};
  std::atomic<bool> m_lastFlipNonBlocking{false};
  bool m_flipFailed{false};

  std::vector<std::unique_ptr<CDRMPlane>> m_planes;

private:
  bool FindConnector();
  bool FindEncoder();
  bool FindCrtc();
  bool FindPreferredMode();
  bool RestoreOriginalMode();
  RESOLUTION_INFO GetResolutionInfo(drmModeModeInfoPtr mode);
  void PrintDrmDeviceInfo(drmDevicePtr device);
  uint32_t GetOpaqueFormat(struct gbm_bo* bo, CDRMPlane* plane);

  int m_renderFd{-1};
  const char* m_renderDevicePath{nullptr};

  int m_drm_quirks{0};
  std::vector<std::unique_ptr<CDRMConnector>> m_connectors;
  std::vector<std::unique_ptr<CDRMEncoder>> m_encoders;
  std::vector<std::unique_ptr<CDRMCrtc>> m_crtcs;
  // 8-bit formats first: Direct-to-Plane needs full 8-bit alpha for GUI overlay.
  // 10-bit formats are available for single-plane HDR rendering when requested.
  std::vector<outputformat> m_output_formats = {{DRM_FORMAT_ARGB8888, 8, 8, false, {}},
                                                {DRM_FORMAT_XRGB8888, 8, 0, false, {}},
                                                {DRM_FORMAT_ARGB2101010, 10, 2, false, {}},
                                                {DRM_FORMAT_XRGB2101010, 10, 0, false, {}}};

  struct
  {
    uint32_t format{DRM_FORMAT_INVALID};
    uint64_t modifier{DRM_FORMAT_MOD_INVALID};
    uint32_t planeId{0};
    uint32_t opaque{DRM_FORMAT_INVALID};
  } m_opaqueFormat;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
