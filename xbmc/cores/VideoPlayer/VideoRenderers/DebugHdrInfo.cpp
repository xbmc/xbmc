/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugHdrInfo.h"

#include "DVDStreamInfo.h"
#include "utils/HDRCapabilities.h"
#include "utils/StringUtils.h"

#include <cmath>
#include <utility>
#include <vector>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
}

namespace
{
std::string PrimariesName(AVColorPrimaries primaries)
{
  switch (primaries)
  {
    case AVCOL_PRI_BT709:
      return "BT.709";
    case AVCOL_PRI_BT2020:
      return "BT.2020";
    case AVCOL_PRI_SMPTE431:
    case AVCOL_PRI_SMPTE432:
      return "P3";
    default:
      return {};
  }
}

//! The gamut a mastering display had, told by its red primary, which differs most between them
std::string MasteringGamut(const AVMasteringDisplayMetadata& mastering)
{
  if (!mastering.has_primaries || mastering.display_primaries[0][0].den == 0)
    return {};
  const double redX = av_q2d(mastering.display_primaries[0][0]);
  if (std::abs(redX - 0.708) < 0.01)
    return "BT.2020";
  if (std::abs(redX - 0.680) < 0.01)
    return "P3";
  if (std::abs(redX - 0.640) < 0.01)
    return "BT.709";
  return {};
}

std::string DolbyVision(const AVDOVIDecoderConfigurationRecord& dovi)
{
  std::string text = "Dolby Vision";
  if (dovi.dv_profile == 0)
    return text;
  text += StringUtils::Format(" P{}", dovi.dv_profile);
  if (dovi.dv_profile == 8)
    text += StringUtils::Format(".{}", dovi.dv_bl_signal_compatibility_id);
  if (dovi.dv_level > 0)
    text += StringUtils::Format(" L{}", dovi.dv_level);
  // The base layer is what players without Dolby Vision show
  switch (dovi.dv_bl_signal_compatibility_id)
  {
    case 0:
      text += dovi.dv_profile == 7 ? ", HDR10 base" : ", no base layer";
      break;
    case 1:
      text += ", HDR10 base";
      break;
    case 2:
      text += ", SDR base";
      break;
    case 4:
      text += ", HLG base";
      break;
    default:
      break;
  }
  if (dovi.el_present_flag)
    text += ", enhancement layer";
  if (!dovi.rpu_present_flag)
    text += ", no RPU";
  return text;
}
} // namespace

std::string KODI::DEBUG_HDR::Describe(const CDVDStreamInfo& hints, const CHDRCapabilities& display)
{
  const bool pq = hints.colorTransferCharacteristic == AVCOL_TRC_SMPTE2084;
  const bool hlg = hints.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67;

  std::vector<std::string> parts;
  switch (hints.hdrType)
  {
    case StreamHdrType::HDR_TYPE_DOLBYVISION:
      parts.emplace_back(DolbyVision(hints.dovi));
      break;
    case StreamHdrType::HDR_TYPE_HDR10PLUS:
      parts.emplace_back("HDR10+");
      break;
    case StreamHdrType::HDR_TYPE_HDR10:
      parts.emplace_back("HDR10");
      break;
    case StreamHdrType::HDR_TYPE_HLG:
      parts.emplace_back("HLG");
      break;
    default:
      if (pq)
        parts.emplace_back("PQ");
      else if (hlg)
        parts.emplace_back("HLG");
      else
      {
        const std::string primaries = PrimariesName(hints.colorPrimaries);
        std::string sdr = "none, SDR";
        if (!primaries.empty())
          sdr += " " + primaries;
        // 0 is not known, e.g. from add-ons
        if (hints.bitdepth > 0)
          sdr += StringUtils::Format(" {}-bit", hints.bitdepth);
        return sdr;
      }
      break;
  }

  // Zeros in the stream mean not known
  if (hints.contentLightMetadata)
  {
    std::vector<std::string> light;
    if (hints.contentLightMetadata->MaxCLL > 0)
      light.emplace_back(StringUtils::Format("MaxCLL {}", hints.contentLightMetadata->MaxCLL));
    if (hints.contentLightMetadata->MaxFALL > 0)
      light.emplace_back(StringUtils::Format("MaxFALL {}", hints.contentLightMetadata->MaxFALL));
    if (!light.empty())
      parts.emplace_back(StringUtils::Join(light, " / ") + " nits");
  }
  if (hints.masteringMetadata && hints.masteringMetadata->has_luminance &&
      hints.masteringMetadata->max_luminance.num > 0)
  {
    std::string mastering = StringUtils::Format("mastering {:.0f} / {:.4g} nits",
                                                av_q2d(hints.masteringMetadata->max_luminance),
                                                av_q2d(hints.masteringMetadata->min_luminance));
    if (const std::string gamut = MasteringGamut(*hints.masteringMetadata); !gamut.empty())
      mastering += ", " + gamut;
    parts.emplace_back(std::move(mastering));
  }
  std::string text = StringUtils::Join(parts, " · ");

  // Where the picture goes isn't known: some hardware decoders play Dolby Vision they find in the
  // stream by themselves, the system can convert it for the display, and Kodi can tone map a picture
  // decoded in hardware
  std::vector<std::string> formats;
  if (display.SupportsHDR10())
    formats.emplace_back("HDR10");
  if (display.SupportsHDR10Plus())
    formats.emplace_back("HDR10+");
  if (display.SupportsHLG())
    formats.emplace_back("HLG");
  if (display.SupportsDolbyVision())
    formats.emplace_back("DV");

  // Also empty where the platform can't tell
  text += "\ndisplay reports: " + (formats.empty() ? "nothing" : StringUtils::Join(formats, ", "));
  return text;
}
