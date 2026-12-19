/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMCrtc.h"
#include "DRMObject.h"
#include "DRMPlaneStack.h"

#include <map>

#include <drm_fourcc.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

enum PlaneType
{
  PLANE_TYPE_OVERLAY,
  PLANE_TYPE_PRIMARY,
  PLANE_TYPE_CURSOR,
  PLANE_TYPE_UNKNOWN,
  PLANE_TYPE_ANY,
};

class CDRMPlane : public CDRMObject
{
public:
  explicit CDRMPlane(int fd, uint32_t plane);
  CDRMPlane(const CDRMPlane&) = delete;
  CDRMPlane& operator=(const CDRMPlane&) = delete;
  ~CDRMPlane() = default;

  uint32_t GetPlaneId() const { return m_plane->plane_id; }

  void FindModifiers();

  void SetFormat(const uint32_t newFormat) { m_format = newFormat; }
  uint32_t GetFormat() const { return m_format; }
  void SetModifier(const uint64_t newModifier) { m_modifier = newModifier; }
  uint64_t GetModifier() const { return m_modifier; }
  std::vector<uint64_t>& GetModifiersForFormat(uint32_t format) { return m_modifiers_map[format]; }
  std::vector<uint32_t> GetFormats() const
  {
    return {m_plane->formats, m_plane->formats + m_plane->count_formats};
  }

  bool SupportsFormat(uint32_t format);
  bool SupportsFormatAndModifier(uint32_t format, uint64_t modifier);
  static bool IsYUV(uint32_t format);
  bool Check(
      uint64_t w, uint64_t h, uint32_t format, uint64_t modifier, CDRMCrtc* crtc, PlaneType type);
  //! \brief The zpos of this plane, at the level in levels when it has one there
  PlaneZpos GetZpos(const PlaneLevels& levels);
  //! \brief Add to levels what puts this plane above the other one
  bool MoveOnTopOf(CDRMPlane* other, PlaneLevels& levels);
  //! \brief Whether MoveOnTopOf() finds levels that put this plane above the other one
  bool CanMoveOnTopOf(CDRMPlane* other, const PlaneLevels& levels);

private:
  struct DrmModePlaneDeleter
  {
    void operator()(drmModePlane* p) { drmModeFreePlane(p); }
  };

  std::unique_ptr<drmModePlane, DrmModePlaneDeleter> m_plane;

  std::map<uint32_t, std::vector<uint64_t>> m_modifiers_map;
  uint32_t m_format{DRM_FORMAT_INVALID};
  uint64_t m_modifier{DRM_FORMAT_MOD_INVALID};
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
