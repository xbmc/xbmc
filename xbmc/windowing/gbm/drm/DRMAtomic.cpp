/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMAtomic.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/Settings.h"
#include "utils/log.h"

#include <chrono>
#include <errno.h>
#include <mutex>
#include <string.h>
#include <thread>

#include <drm_fourcc.h>
#include <drm_mode.h>
#include <fcntl.h>
#include <unistd.h>

using namespace KODI::WINDOWING::GBM;

namespace
{

class CTestFramebuffer
{
public:
  CTestFramebuffer(int fd, uint32_t width, uint32_t height, uint32_t format) : m_fd(fd)
  {
    const bool nv12 = format == DRM_FORMAT_NV12;
    drm_mode_create_dumb dumb{};
    dumb.width = width;
    dumb.height = nv12 ? height * 3 / 2 : height;
    dumb.bpp = nv12 ? 8 : 32;
    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb) < 0)
      return;

    m_handle = dumb.handle;
    const uint32_t handles[4] = {m_handle, nv12 ? m_handle : 0};
    const uint32_t pitches[4] = {dumb.pitch, nv12 ? dumb.pitch : 0};
    const uint32_t offsets[4] = {0, nv12 ? dumb.pitch * height : 0};
    drmModeAddFB2(fd, width, height, format, handles, pitches, offsets, &m_fb, 0);
  }
  CTestFramebuffer(const CTestFramebuffer&) = delete;
  ~CTestFramebuffer()
  {
    drm_mode_destroy_dumb dumb{.handle = m_handle};
    if (m_fb)
      drmModeRmFB(m_fd, m_fb);
    if (m_handle)
      drmIoctl(m_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dumb);
  }

  uint32_t Get() const { return m_fb; }

private:
  const int m_fd;
  uint32_t m_handle{0};
  uint32_t m_fb{0};
};

} // unnamed namespace

void CDRMAtomic::DrmAtomicCommit(int fb_id, int flags, bool rendered, bool videoLayer)
{
  m_videoPlaneRefused = false;

  CDRMPlane* outputPlane = GetOutputPlane();

  bool carriesLevels = AddPlaneLevels(*m_req, m_plane_levels);

  if (m_old_crtc != nullptr)
  {
    if (m_old_crtc->GetId() != m_crtc->GetId())
    {
      AddProperty(m_old_crtc, "ACTIVE", 0);
      AddProperty(m_old_crtc, "MODE_ID", 0);
      flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    }

    const auto id = [](const CDRMPlane* plane) { return plane ? plane->GetId() : 0; };
    // the page plane goes off unless this frame shows a page on it
    const uint32_t page = m_req->Lights(m_overlay_plane) ? id(m_overlay_plane) : 0;

    for (const auto& plane : m_planes)
    {
      if (IsStackedPlane(plane->GetId(), id(outputPlane), id(m_video_plane), page))
        continue;

      uint64_t planeid = plane->GetPropertyValue("CRTC_ID").value_or(0);
      if (planeid == m_crtc->GetId() || planeid == m_old_crtc->GetId())
      {
        AddProperty(plane.get(), "CRTC_ID", 0);
        AddProperty(plane.get(), "FB_ID", 0);
      }

      // below disables the planes which are not in our crtcs, in other words
      // crts attached to other connectors (ie: 2nd monitor), amdgpu requires at least
      // one primary plane to enable crtcs, if we disable rest of the planes in amdgpu
      // atomic commit will fail
      if (!(HasQuirk(QUIRK_NEEDSPRIMARY)))
      {
        AddProperty(plane.get(), "CRTC_ID", 0);
        AddProperty(plane.get(), "FB_ID", 0);
      }
    }
    m_old_crtc = nullptr;
  }

  if (flags & DRM_MODE_ATOMIC_ALLOW_MODESET)
  {
    if (!AddProperty(m_connector, "CRTC_ID", m_crtc->GetCrtcId()))
      return;

    auto modeBlob = std::make_shared<CDRMPropertyBlob>(m_fd, m_mode, sizeof(*m_mode));
    if (!AddBlobProperty(m_crtc, "MODE_ID", modeBlob))
      return;

    if (!AddProperty(m_crtc, "ACTIVE", m_active ? 1 : 0))
      return;
  }

  if (rendered)
  {
    AddProperty(outputPlane, "FB_ID", fb_id);
    AddProperty(outputPlane, "CRTC_ID", m_crtc->GetCrtcId());
    AddProperty(outputPlane, "SRC_X", 0);
    AddProperty(outputPlane, "SRC_Y", 0);
    AddProperty(outputPlane, "SRC_W", m_width << 16);
    AddProperty(outputPlane, "SRC_H", m_height << 16);
    AddProperty(outputPlane, "CRTC_X", 0);
    AddProperty(outputPlane, "CRTC_Y", 0);
    AddProperty(outputPlane, "CRTC_W", m_mode->hdisplay);
    AddProperty(outputPlane, "CRTC_H", m_mode->vdisplay);
    AddFences(outputPlane);
  }
  //! @todo Reaching out to the window manager and application player
  //! singletons from inside the DRM layer is a layering violation. The
  //! "should the GUI plane be attached this frame" decision is GUI/player
  //! policy and should be computed at the WinSystem caller and passed in
  //! as a parameter on FlipPage. Until that refactor lands, do the lookups
  //! in place to match the surrounding master code pattern.
  else if (m_gui_plane && m_video_plane &&
           !CServiceBroker::GetGUI()->GetWindowManager().HasVisibleControls() &&
           !CServiceBroker::GetGUI()->GetWindowManager().HasVisibleMediaOverlay() &&
           !CServiceBroker::GetAppComponents()
                .GetComponent<CApplicationPlayer>()
                ->HasVisibleOverlay() &&
           !HasQuirk(QUIRK_NEEDSPRIMARY))
  {
    AddProperty(m_gui_plane, "FB_ID", 0);
    AddProperty(m_gui_plane, "CRTC_ID", 0);
  }

  if (CServiceBroker::GetLogging().CanLogComponent(LOGWINDOWING))
    m_req->LogAtomicRequest();

  auto ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
  if (ret < 0)
  {
    CLog::LogF(LOGERROR,
               "test commit failed: ({}) - falling back to last successful atomic "
               "request",
               strerror(errno));

    if (videoLayer && m_video_plane)
      m_videoPlaneRefused = PassesWithout(m_video_plane, flags);

    ret = UseLastRequest() ? 0 : -1;
    carriesLevels = false;

    // update the old atomic request with the new fb id to avoid tearing
    if (ret == 0 && rendered)
    {
      AddProperty(outputPlane, "FB_ID", fb_id);
      AddProperty(outputPlane, "CRTC_ID", m_crtc->GetCrtcId());
      AddProperty(outputPlane, "SRC_X", 0);
      AddProperty(outputPlane, "SRC_Y", 0);
      AddProperty(outputPlane, "SRC_W", m_width << 16);
      AddProperty(outputPlane, "SRC_H", m_height << 16);
      AddProperty(outputPlane, "CRTC_X", 0);
      AddProperty(outputPlane, "CRTC_Y", 0);
      AddProperty(outputPlane, "CRTC_W", m_mode->hdisplay);
      AddProperty(outputPlane, "CRTC_H", m_mode->vdisplay);
      AddFences(outputPlane);
    }
  }

  if (ret == 0)
  {
    ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags, nullptr);
    if (ret < 0)
      CLog::LogF(LOGERROR, "atomic commit failed: {}", strerror(errno));
  }

  // a failed request is not kept, so a fallback the kernel refused is not tried again
  if (ret < 0)
  {
    m_atomicRequestQueue.pop_back();
  }
  else
  {
    if (rendered || videoLayer)
      m_lastFlipNonBlocking.store((flags & DRM_MODE_ATOMIC_NONBLOCK) != 0,
                                  std::memory_order_relaxed);

    // Sync the property cache with values the kernel accepted.
    // This must happen after a successful commit so that
    // GetPropertyValue() returns current state (e.g. CRTC_ID=0
    // after Disable()). Without this, stale cached values cause
    // incorrect plane cleanup on subsequent video playback.
    m_req->CacheProperties();
    if (carriesLevels)
      m_plane_levels.clear();

    if (rendered)
      m_flipFailed = false;

    while (m_atomicRequestQueue.size() > 1)
      m_atomicRequestQueue.pop_front();
  }

  if (m_inFenceFd != -1)
  {
    close(m_inFenceFd);
    m_inFenceFd = -1;
  }

  m_atomicRequestQueue.emplace_back(std::make_unique<CDRMAtomicRequest>());
  m_req = m_atomicRequestQueue.back().get();
}

bool CDRMAtomic::UseLastRequest()
{
  if (m_atomicRequestQueue.size() < 2)
    return false;

  auto lastRequest = m_atomicRequestQueue.front().get();
  CDRMAtomicRequest::LogAtomicDiff(m_req, lastRequest);

  m_atomicRequestQueue.pop_back();
  m_req = lastRequest;

  // the fences of the frame it was committed with are closed by now
  m_req->RemoveProperty("IN_FENCE_FD");
  m_req->RemoveProperty("OUT_FENCE_PTR");
  return true;
}

void CDRMAtomic::AddFences(CDRMPlane* plane)
{
  if (m_inFenceFd == -1)
    return;

  AddProperty(m_crtc, "OUT_FENCE_PTR", reinterpret_cast<uint64_t>(&m_outFenceFd));
  AddProperty(plane, "IN_FENCE_FD", m_inFenceFd);
}

void CDRMAtomic::FlipPage(struct gbm_bo* bo, bool rendered, bool videoLayer, bool async)
{
  std::unique_lock lock(m_reqLock);

  struct drm_fb* drm_fb = nullptr;
  uint32_t flags = 0;

  if (rendered)
  {
    m_flipFailed = true; // cleared once the commit succeeds

    drm_fb = CDRMUtils::DrmFbGetFromBo(bo);
    if (!drm_fb)
    {
      CLog::LogF(LOGERROR, "Failed to get a new FBO");
      return;
    }

    if (async && !m_need_modeset)
      flags |= DRM_MODE_ATOMIC_NONBLOCK;
  }

  if (m_need_modeset)
  {
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    m_need_modeset = false;
    CLog::LogF(LOGDEBUG, "Execute modeset at next commit");
  }

  DrmAtomicCommit(!drm_fb ? 0 : drm_fb->fb_id, flags, rendered, videoLayer);
}

bool CDRMAtomic::InitDrm()
{
  bool opened = CDRMUtils::OpenDrm(true);

  // At cold boot a connector's EDID/HPD probe may not have completed, so
  // OpenDrm(true) transiently fails with no connector even though an
  // atomic-capable display is attached. Retry a few times with a short delay,
  // but only when the hardware is atomic capable so a not-yet-ready display is
  // given time to appear. Genuinely non-atomic hardware skips the retry and
  // returns immediately, so a legacy fall-through is never delayed.
  if (!opened && SupportsAtomicModesetting())
  {
    constexpr int maxPasses = 3;
    constexpr auto retryDelay = std::chrono::milliseconds(500);

    for (int pass = 1; !opened && pass < maxPasses; ++pass)
    {
      CLog::LogF(LOGWARNING,
                 "atomic-capable device present but no connector ready, re-scanning ({}/{})", pass,
                 maxPasses);
      std::this_thread::sleep_for(retryDelay);
      opened = CDRMUtils::OpenDrm(true);
    }
  }

  if (!opened)
    return false;

  auto ret = drmSetClientCap(m_fd, DRM_CLIENT_CAP_ATOMIC, 1);
  if (ret)
  {
    CLog::LogF(LOGERROR, "no atomic modesetting support: {}", strerror(errno));
    return false;
  }

  m_atomicRequestQueue.emplace_back(std::make_unique<CDRMAtomicRequest>());
  m_req = m_atomicRequestQueue.back().get();

  if (!CDRMUtils::InitDrm())
    return false;

  std::vector<PlaneZpos> zpos;
  for (const auto& plane : m_planes)
    zpos.push_back(plane->GetZpos());
  m_original_levels = MutablePlaneLevels(zpos);

  CLog::LogF(LOGDEBUG, "initialized atomic DRM");

  return true;
}

CDRMAtomic::~CDRMAtomic()
{
  std::unique_lock lock(m_reqLock);

  // here, not in DestroyDrm(), which ~CDRMUtils() reaches only as CDRMUtils::DestroyDrm()
  CDRMAtomicRequest restore;
  if (AddPlaneLevels(restore, m_original_levels) && restore.HasProperties() &&
      drmModeAtomicCommit(m_fd, restore.Get(), 0, nullptr) < 0)
    CLog::LogF(LOGERROR, "restoring the zpos levels failed: {}", strerror(errno));
}

void CDRMAtomic::DestroyDrm()
{
  {
    std::unique_lock lock(m_reqLock);

    // release the queued requests, and with them the blobs they own, while the fd is still open
    m_req = nullptr;
    m_atomicRequestQueue.clear();
  }

  CDRMUtils::DestroyDrm();
}

bool CDRMAtomic::SupportsAtomicModesetting()
{
  int numDevices = drmGetDevices2(0, nullptr, 0);
  if (numDevices <= 0)
    return false;

  std::vector<drmDevicePtr> devices(numDevices);
  if (drmGetDevices2(0, devices.data(), devices.size()) < 0)
    return false;

  bool atomic = false;
  for (const auto device : devices)
  {
    if (!(device->available_nodes & 1 << DRM_NODE_PRIMARY))
      continue;

    int fd = open(device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);
    if (fd < 0)
      continue;

    // The atomic client cap is a device property gated on the driver's atomic
    // support, not on any connector, so testing it needs only the fd.
    if (drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0)
      atomic = true;

    close(fd);

    if (atomic)
      break;
  }

  drmFreeDevices(devices.data(), devices.size());
  return atomic;
}

bool CDRMAtomic::SetVideoMode(const RESOLUTION_INFO& res, struct gbm_bo* bo)
{
  m_need_modeset = true;

  return true;
}

bool CDRMAtomic::SetActive(bool active)
{
  m_need_modeset = true;
  m_active = active;

  return true;
}

bool CDRMAtomic::AddProperty(CDRMObject* object, const char* name, uint64_t value)
{
  if (!object)
    return false;

  std::unique_lock lock(m_reqLock);
  if (!m_req)
    return false;

  return m_req->AddProperty(object, name, value);
}

bool CDRMAtomic::AddBlobProperty(CDRMObject* object,
                                 const char* name,
                                 const std::shared_ptr<CDRMPropertyBlob>& blob)
{
  if (!object || !blob || !blob->IsValid())
    return false;

  std::unique_lock lock(m_reqLock);
  if (!m_req || !m_req->AddProperty(object, name, blob->Get()))
    return false;

  m_req->HoldBlob(blob);
  return true;
}

bool CDRMAtomic::CommitProperty(CDRMObject* object, const char* name, uint64_t value)
{
  if (!object)
    return false;

  CDRMAtomicRequest request;
  if (!request.AddProperty(object, name, value))
    return false;

  if (drmModeAtomicCommit(m_fd, request.Get(), DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) < 0)
  {
    CLog::LogF(LOGERROR, "atomic commit of {} failed: {}", name, strerror(errno));
    return false;
  }

  request.CacheProperties();
  return true;
}

bool CDRMAtomic::TestProperties(CDRMObject* object,
                                const std::vector<std::pair<const char*, uint64_t>>& properties)
{
  CDRMAtomicRequest request;
  for (const auto& [name, value] : properties)
    if (!request.AddProperty(object, name, value))
      return false;

  return drmModeAtomicCommit(m_fd, request.Get(), DRM_MODE_ATOMIC_TEST_ONLY, nullptr) == 0;
}

bool CDRMAtomic::PassesWithout(CDRMObject* object, int flags)
{
  CDRMAtomicRequest request;
  if (!request.CopyWithout(*m_req, object))
    return false;

  return drmModeAtomicCommit(m_fd, request.Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr) == 0;
}

bool CDRMAtomic::AddPlaneLevels(CDRMAtomicRequest& request, const PlaneLevels& levels)
{
  for (const auto& plane : m_planes)
  {
    const auto level = levels.find(plane->GetId());
    if (level == levels.end() || plane->GetPropertyValue("zpos") == level->second)
      continue;

    if (!request.AddProperty(plane.get(), "zpos", level->second))
      return false;
  }

  return true;
}

bool CDRMAtomic::TestPlaneRoles(const PlaneRoles& roles, CDRMCrtc* crtc, uint32_t fb, bool lit)
{
  const uint32_t width = m_mode->hdisplay;
  const uint32_t height = m_mode->vdisplay;
  const CTestFramebuffer page(m_fd, width, height, DRM_FORMAT_ARGB8888);
  const CTestFramebuffer video(m_fd, width, height, DRM_FORMAT_NV12);
  const CDRMPropertyBlob mode(m_fd, m_mode, sizeof(*m_mode));
  CDRMAtomicRequest request;

  if ((roles.page && !page.Get()) || (lit && !video.Get()))
  {
    CLog::LogF(LOGDEBUG, "no buffer to test the planes with");
    return false;
  }

  if (m_crtc != crtc)
  {
    request.AddProperty(m_crtc, "ACTIVE", 0);
    request.AddProperty(m_crtc, "MODE_ID", 0);
  }
  request.AddProperty(m_connector, "CRTC_ID", crtc->GetCrtcId());
  request.AddProperty(crtc, "MODE_ID", mode.Get());
  request.AddProperty(crtc, "ACTIVE", 1);
  if (!AddPlaneLevels(request, roles.levels))
    return false;

  const auto shown = [&](uint32_t id) -> uint32_t
  {
    if (id == roles.gui)
      return fb;
    if (id == roles.page)
      return page.Get();
    return id == roles.video && lit ? video.Get() : 0;
  };

  for (const auto& plane : m_planes)
  {
    const uint32_t id = plane->GetId();
    if (!IsStackedPlane(id, roles.gui, roles.video, roles.page) &&
        plane->GetPropertyValue("CRTC_ID") != crtc->GetCrtcId())
      continue;

    const uint32_t planeFb = shown(id);
    request.AddProperty(plane.get(), "FB_ID", planeFb);
    request.AddProperty(plane.get(), "CRTC_ID", planeFb ? crtc->GetCrtcId() : 0);
    if (!planeFb)
      continue;

    request.AddProperty(plane.get(), "SRC_X", 0);
    request.AddProperty(plane.get(), "SRC_Y", 0);
    request.AddProperty(plane.get(), "SRC_W", (id == roles.gui ? m_width : width) << 16);
    request.AddProperty(plane.get(), "SRC_H", (id == roles.gui ? m_height : height) << 16);
    request.AddProperty(plane.get(), "CRTC_X", 0);
    request.AddProperty(plane.get(), "CRTC_Y", 0);
    request.AddProperty(plane.get(), "CRTC_W", width);
    request.AddProperty(plane.get(), "CRTC_H", height);
  }

  const uint32_t flags = DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET;
  if (drmModeAtomicCommit(m_fd, request.Get(), flags, nullptr) == 0)
    return true;

  CLog::LogF(LOGDEBUG, "test commit with the video plane {} failed: {}", lit ? "lit" : "unlit",
             strerror(errno));
  return false;
}

CDRMAtomic::CDRMAtomicRequest::CDRMAtomicRequest() : m_atomicRequest(drmModeAtomicAlloc())
{
}

bool CDRMAtomic::CDRMAtomicRequest::AddProperty(CDRMObject* object,
                                                const char* name,
                                                uint64_t value)
{
  uint32_t propertyId = object->GetPropertyId(name);
  if (propertyId == 0)
    return false;

  return AddItem(object, propertyId, value);
}

bool CDRMAtomic::CDRMAtomicRequest::AddItem(CDRMObject* object, uint32_t propertyId, uint64_t value)
{
  int ret = drmModeAtomicAddProperty(m_atomicRequest.get(), object->GetId(), propertyId, value);
  if (ret < 0)
    return false;

  m_atomicRequestItems[object][propertyId] = value;
  return true;
}

bool CDRMAtomic::CDRMAtomicRequest::CopyWithout(const CDRMAtomicRequest& source, CDRMObject* object)
{
  if (!source.m_atomicRequestItems.contains(object))
    return false;

  for (const auto& [other, properties] : source.m_atomicRequestItems)
  {
    if (other == object)
      continue;

    for (const auto& [propertyId, value] : properties)
      if (!AddItem(other, propertyId, value))
        return false;
  }

  return true;
}

void CDRMAtomic::CDRMAtomicRequest::RemoveProperty(const char* name)
{
  for (auto& [object, properties] : m_atomicRequestItems)
    properties.erase(object->GetPropertyId(name));

  // a libdrm request only grows, so it is built again from what is left
  m_atomicRequest.reset(drmModeAtomicAlloc());
  for (const auto& [object, properties] : m_atomicRequestItems)
  {
    for (const auto& [propertyId, value] : properties)
      drmModeAtomicAddProperty(m_atomicRequest.get(), object->GetId(), propertyId, value);
  }
}

bool CDRMAtomic::CDRMAtomicRequest::Lights(CDRMObject* plane) const
{
  const auto properties = m_atomicRequestItems.find(plane);
  if (properties == m_atomicRequestItems.end())
    return false;

  const auto fb = properties->second.find(plane->GetPropertyId("FB_ID"));
  return fb != properties->second.end() && fb->second != 0;
}

void CDRMAtomic::CDRMAtomicRequest::CacheProperties()
{
  for (const auto& [object, properties] : m_atomicRequestItems)
  {
    for (const auto& [propertyId, value] : properties)
    {
      object->CachePropertyValue(propertyId, value);
    }
  }
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicDiff(CDRMAtomicRequest* current,
                                                  CDRMAtomicRequest* old)
{
  std::map<CDRMObject*, std::map<uint32_t, uint64_t>> atomicDiff;

  for (const auto& object : current->m_atomicRequestItems)
  {
    auto sameObject = old->m_atomicRequestItems.find(object.first);
    if (sameObject != old->m_atomicRequestItems.end())
    {
      std::map<uint32_t, uint64_t> propertyDiff;

      std::ranges::set_difference(current->m_atomicRequestItems[object.first],
                                  old->m_atomicRequestItems[object.first],
                                  std::inserter(propertyDiff, propertyDiff.begin()));

      atomicDiff[object.first] = propertyDiff;
    }
    else
    {
      atomicDiff[object.first] = current->m_atomicRequestItems[object.first];
    }
  }

  CLog::LogF(LOGDEBUG, "DRM Atomic Request Diff:");

  LogAtomicRequest(LOGERROR, atomicDiff);
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicRequest()
{
  CLog::LogF(LOGDEBUG, "DRM Atomic Request:");
  LogAtomicRequest(LOGDEBUG, m_atomicRequestItems);
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicRequest(
    uint8_t logLevel, std::map<CDRMObject*, std::map<uint32_t, uint64_t>>& atomicRequestItems)
{
  std::string message;
  for (const auto& object : atomicRequestItems)
  {
    message.append("\nObject: " + object.first->GetTypeName() +
                   "\tID: " + std::to_string(object.first->GetId()));
    for (const auto& property : object.second)
      message.append("\n  Property: " + object.first->GetPropertyName(property.first) +
                     "\tID: " + std::to_string(property.first) +
                     "\tValue: " + std::to_string(property.second));
  }

  CLog::LogF(logLevel, "{}", message);
}

void CDRMAtomic::CDRMAtomicRequest::DrmModeAtomicReqDeleter::operator()(drmModeAtomicReqPtr p) const
{
  drmModeAtomicFree(p);
};
