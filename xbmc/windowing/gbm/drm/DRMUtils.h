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
  //! \brief The plane that shows the GUI framebuffer while it is not the GUI plane's, or the GUI
  //!        plane
  CDRMPlane* GetOutputPlane() const { return m_output_plane ? m_output_plane : m_gui_plane; }
  //! \brief The first plane of the crtc that takes \p format, as the window's first fit, or
  //!        nullptr
  CDRMPlane* FindOutputPlane(uint32_t format);
  //! \brief Show the GUI framebuffer on \p plane, or back on the GUI plane for nullptr
  void SetOutputPlane(CDRMPlane* plane);
  bool IsLastFlipNonBlocking() const
  {
    return m_lastFlipNonBlocking.load(std::memory_order_relaxed);
  }
  CDRMCrtc* GetCrtc() const { return m_crtc; }
  CDRMConnector* GetConnector() const { return m_connector; }
  std::vector<outputformat>& GetOutputFormats() { return m_output_formats; }
  //! \brief The plane between the video and the GUI plane that shows a page, or nullptr
  CDRMPlane* GetOverlayPlane() const { return m_overlay_plane; }
  //! \brief Give the planes their roles, see ChoosePlaneRoles(), tested with a buffer of the GUI
  bool FindGuiPlane(uint32_t format, uint64_t modifier, struct gbm_bo* bo);
  bool UpdateDirectToPlane();
  bool DirectToPlaneChanged() const;
  bool IsDirectToPlane() const { return m_directToPlane; }
  bool FindVideoAndGuiPlane(uint32_t format, uint64_t modifier, uint64_t width, uint64_t height);
  void ReleaseVideoPlane() { m_video_plane = nullptr; }
  //! \brief The formats and modifiers FindVideoAndGuiPlane() can take for video
  std::vector<std::pair<uint32_t, uint64_t>> GetVideoFormats();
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
  drm_fb* DrmFbGetFromBo(struct gbm_bo* bo);
  //! \brief Whether commits place planes, so that planes other than the GUI plane have a role
  virtual bool StacksPlanes() const { return false; }
  //! \brief Whether the crtc takes the planes stacked and showing: the GUI plane \p fb, the page
  //!        plane and, when \p lit, the video plane a framebuffer of their own
  virtual bool TestPlaneRoles(const PlaneRoles& roles, CDRMCrtc* crtc, uint32_t fb, bool lit)
  {
    return false;
  }

  int m_fd{-1};
  CDRMConnector* m_connector{nullptr};
  CDRMEncoder* m_encoder{nullptr};
  CDRMCrtc* m_crtc{nullptr};
  CDRMCrtc* m_old_crtc{nullptr};
  CDRMCrtc* m_orig_crtc{nullptr};
  CDRMPlane* m_video_plane{nullptr};
  CDRMPlane* m_gui_plane{nullptr};
  CDRMPlane* m_output_plane{nullptr};
  std::atomic<CDRMPlane*> m_overlay_plane{nullptr};
  // zpos levels of the plane roles, for the next commit to carry
  PlaneLevels m_plane_levels;
  drmModeModeInfo* m_mode = nullptr;

  int m_width = 0;
  int m_height = 0;

  int m_inFenceFd{-1};
  int m_outFenceFd{-1};
  std::atomic<bool> m_lastFlipNonBlocking{false};
  bool m_flipFailed{false};

  std::vector<std::unique_ptr<CDRMPlane>> m_planes;

private:
  PlaneAbilities GetPlaneAbilities(CDRMPlane* plane,
                                   CDRMCrtc* crtc,
                                   uint32_t format,
                                   uint64_t modifier);
  CDRMPlane* GetPlane(uint32_t id) const;
  bool GuiPlaneBlends() const;
  bool FindConnector();
  bool FindEncoder();
  bool FindCrtc();
  bool FindPreferredMode();
  bool RestoreOriginalMode();
  RESOLUTION_INFO GetResolutionInfo(drmModeModeInfoPtr mode);
  void PrintDrmDeviceInfo(drmDevicePtr device);

  int m_renderFd{-1};
  const char* m_renderDevicePath{nullptr};

  // takes a video under the GUI plane; m_video_plane while one shows on it
  std::atomic<CDRMPlane*> m_video_role_plane{nullptr};
  std::atomic<bool> m_directToPlane{false};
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
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
