/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMPlane.h"

#include "DRMUtils.h"
#include "utils/DRMHelpers.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>

using namespace KODI::WINDOWING::GBM;

namespace
{

constexpr std::array YuvFormats = {
    DRM_FORMAT_YUYV,   DRM_FORMAT_YVYU,     DRM_FORMAT_UYVY,        DRM_FORMAT_VYUY,
    DRM_FORMAT_AYUV,   DRM_FORMAT_XYUV8888, DRM_FORMAT_VUY888,      DRM_FORMAT_VUY101010,
    DRM_FORMAT_Y210,   DRM_FORMAT_Y212,     DRM_FORMAT_Y216,        DRM_FORMAT_Y410,
    DRM_FORMAT_Y412,   DRM_FORMAT_Y416,     DRM_FORMAT_YUV420_8BIT, DRM_FORMAT_YUV420_10BIT,
    DRM_FORMAT_NV12,   DRM_FORMAT_NV21,     DRM_FORMAT_NV16,        DRM_FORMAT_NV61,
    DRM_FORMAT_NV24,   DRM_FORMAT_NV42,     DRM_FORMAT_NV15,        DRM_FORMAT_NV20,
    DRM_FORMAT_NV30,   DRM_FORMAT_P210,     DRM_FORMAT_P010,        DRM_FORMAT_P012,
    DRM_FORMAT_P016,   DRM_FORMAT_P030,     DRM_FORMAT_Q410,        DRM_FORMAT_Q401,
    DRM_FORMAT_YUV410, DRM_FORMAT_YVU410,   DRM_FORMAT_YUV411,      DRM_FORMAT_YVU411,
    DRM_FORMAT_YUV420, DRM_FORMAT_YVU420,   DRM_FORMAT_YUV422,      DRM_FORMAT_YVU422,
    DRM_FORMAT_YUV444, DRM_FORMAT_YVU444};
}

CDRMPlane::CDRMPlane(int fd, uint32_t plane) : CDRMObject(fd), m_plane(drmModeGetPlane(m_fd, plane))
{
  if (!m_plane)
    throw std::runtime_error("drmModeGetPlane failed: " + std::string{strerror(errno)});

  if (!GetProperties(m_plane->plane_id, DRM_MODE_OBJECT_PLANE))
    throw std::runtime_error("failed to get properties for plane: " +
                             std::to_string(m_plane->plane_id));
}

bool CDRMPlane::SupportsFormat(uint32_t format)
{
  for (uint32_t i = 0; i < m_plane->count_formats; i++)
    if (m_plane->formats[i] == format)
      return true;

  return false;
}

bool CDRMPlane::SupportsFormatAndModifier(uint32_t format, uint64_t modifier)
{
  /*
   * Some broadcom modifiers have parameters encoded which need to be
   * masked out before comparing with reported modifiers.
   */
  if (modifier >> 56 == DRM_FORMAT_MOD_VENDOR_BROADCOM)
    modifier = fourcc_mod_broadcom_mod(modifier);

  if (modifier == DRM_FORMAT_MOD_LINEAR)
  {
    if (!SupportsFormat(format))
    {
      CLog::LogF(LOGDEBUG, "format not supported: {}", DRMHELPERS::FourCCToString(format));
      return false;
    }
  }
  else
  {
    auto formatModifiers = &m_modifiers_map[format];
    if (formatModifiers->empty())
    {
      CLog::LogF(LOGDEBUG, "format not supported: {}", DRMHELPERS::FourCCToString(format));
      return false;
    }

    auto formatModifier = std::ranges::find(*formatModifiers, modifier);
    if (formatModifier == formatModifiers->end())
    {
      CLog::LogF(LOGDEBUG, "modifier ({}) not supported for format ({})",
                 DRMHELPERS::ModifierToString(modifier), DRMHELPERS::FourCCToString(format));
      return false;
    }
  }

  CLog::LogF(LOGDEBUG, "found plane format ({}) and modifier ({})",
             DRMHELPERS::FourCCToString(format), DRMHELPERS::ModifierToString(modifier));

  return true;
}

bool CDRMPlane::IsYUV(uint32_t format)
{
  return std::ranges::find(YuvFormats, format) != YuvFormats.end();
}

void CDRMPlane::FindModifiers()
{
  uint64_t blob_id = GetPropertyValue("IN_FORMATS").value_or(0);

  if (blob_id == 0)
    return;

  drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(m_fd, blob_id);
  if (!blob)
    return;

  drm_format_modifier_blob* header = static_cast<drm_format_modifier_blob*>(blob->data);
  uint32_t* formats =
      reinterpret_cast<uint32_t*>(reinterpret_cast<char*>(header) + header->formats_offset);
  drm_format_modifier* mod = reinterpret_cast<drm_format_modifier*>(
      reinterpret_cast<char*>(header) + header->modifiers_offset);

  for (uint32_t i = 0; i < header->count_formats; i++)
  {
    std::vector<uint64_t> modifiers;
    for (uint32_t j = 0; j < header->count_modifiers; j++)
    {
      if (mod[j].formats & 1ULL << i)
        modifiers.emplace_back(mod[j].modifier);
    }

    m_modifiers_map.emplace(formats[i], modifiers);
  }

  if (blob)
    drmModeFreePropertyBlob(blob);
}

bool CDRMPlane::Check(
    uint64_t w, uint64_t h, uint32_t format, uint64_t modifier, CDRMCrtc* crtc, PlaneType type)
{
  if (crtc != nullptr && !(m_plane->possible_crtcs & (1 << crtc->GetOffset())))
    return false;

  // format and modifier is not supported, invalid format/modifier means ignore
  if (format != DRM_FORMAT_INVALID)
  {
    if (modifier != DRM_FORMAT_MOD_INVALID && !SupportsFormatAndModifier(format, modifier))
      return false;
    if (modifier == DRM_FORMAT_MOD_INVALID && !SupportsFormat(format))
      return false;
  }

  const auto plane_type = GetPropertyValue("type").value_or(PLANE_TYPE_UNKNOWN);

  if (type != PLANE_TYPE_ANY && plane_type != type)
    return false;

  auto input_width_limits = GetRangePropertyLimits("INPUT_WIDTH");
  // check if plane has defined max width and it satifies the buffer width
  if (input_width_limits && input_width_limits->second < w)
    return false;

  // if dont use a cursor plane unless drm hints us it can be used
  // currently only hint is INPUT_WIDTH/HEIGHT attribute provided by rockchip drm
  // in future if any other drm really needs cursor planes we can determine it
  // by carefully inspecting their drm implementation or adding QUIRK_USECURSORPLANES
  if (!input_width_limits && plane_type == PLANE_TYPE_CURSOR)
    return false;

  auto input_height_limits = GetRangePropertyLimits("INPUT_HEIGHT");
  if (input_height_limits && input_height_limits->second < h)
    return false;

  if (!input_height_limits && plane_type == PLANE_TYPE_CURSOR)
    return false;

  return true;
}

PlaneZpos CDRMPlane::GetZpos(const PlaneLevels& levels)
{
  const auto [min, max] =
      GetRangePropertyLimits("zpos").value_or(std::pair<uint64_t, uint64_t>(0, 0));
  const auto level = levels.find(GetId());

  return {.id = GetId(),
          .available = SupportsProperty("zpos"),
          .immutable = IsPropertyImmutable("zpos").value_or(true),
          .level = level != levels.end() ? level->second : GetPropertyValue("zpos").value_or(0),
          .min = min,
          .max = max};
}

bool CDRMPlane::MoveOnTopOf(CDRMPlane* other, PlaneLevels& levels)
{
  if (other == nullptr)
    return false;

  const PlaneZpos top = GetZpos(levels);
  const PlaneZpos bottom = other->GetZpos(levels);

  CLog::LogF(LOGDEBUG, "zpos_available: {}", top.available && bottom.available);
  CLog::LogF(LOGDEBUG, "plane {} zpos: {}[{}-{}], immutable: {}", top.id, top.level, top.min,
             top.max, top.immutable);
  CLog::LogF(LOGDEBUG, "plane {} zpos: {}[{}-{}], immutable: {}", bottom.id, bottom.level,
             bottom.min, bottom.max, bottom.immutable);

  const std::optional<PlaneLevels> moved = StackPlaneLevels(bottom, top);
  if (!moved)
    return false;

  for (const auto& [id, level] : *moved)
  {
    CLog::LogF(LOGDEBUG, "moving plane {} to zpos {}", id, level);
    levels[id] = level;
  }

  return true;
}

bool CDRMPlane::CanMoveOnTopOf(CDRMPlane* other, const PlaneLevels& levels)
{
  return other != nullptr && StackPlaneLevels(other->GetZpos(levels), GetZpos(levels)).has_value();
}
