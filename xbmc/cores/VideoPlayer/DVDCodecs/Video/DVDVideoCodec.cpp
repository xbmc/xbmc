/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodec.h"

#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"

#include <string>
#include <vector>

extern "C"
{
#include <libavutil/pixdesc.h>
}

//******************************************************************************
// VideoPicture
//******************************************************************************
VideoPicture::~VideoPicture()
{
  if (videoBuffer)
  {
    videoBuffer->Release();
  }
}

void VideoPicture::Reset()
{
  if (videoBuffer)
    videoBuffer->Release();
  videoBuffer = nullptr;
  pts = DVD_NOPTS_VALUE;
  dts = DVD_NOPTS_VALUE;
  iFlags = 0;
  iRepeatPicture = 0;
  iDuration = 0;
  iFrameType = 0;
  color_space = AVCOL_SPC_UNSPECIFIED;
  color_range = 0;
  chroma_position = AVCHROMA_LOC_UNSPECIFIED;
  color_primaries = AVColorPrimaries::AVCOL_PRI_UNSPECIFIED;
  color_transfer = AVCOL_TRC_UNSPECIFIED;
  colorBits = 8;
  stereoMode.clear();

  qp_table = nullptr;
  qstride = 0;
  qscale_type = 0;
  pict_type = 0;

  hdrType = StreamHdrType::HDR_TYPE_NONE;
  doviRpu.reset();

  hasDisplayMetadata = false;
  displayMetadata = {};
  hasLightMetadata = false;
  lightMetadata = {};

  iWidth = 0;
  iHeight = 0;
  iDisplayWidth = 0;
  iDisplayHeight = 0;
  containerCrop = {};
}

VideoPicture& VideoPicture::CopyRef(const VideoPicture &pic)
{
  if (videoBuffer)
    videoBuffer->Release();
  *this = pic;
  if (videoBuffer)
    videoBuffer->Acquire();
  return *this;
}

VideoPicture& VideoPicture::SetParams(const VideoPicture &pic)
{
  if (videoBuffer)
    videoBuffer->Release();
  *this = pic;
  videoBuffer = nullptr;
  return *this;
}

bool VideoPicture::IsFullRange(AVColorRange range, AVPixelFormat format)
{
  if (range != AVCOL_RANGE_UNSPECIFIED)
    return range == AVCOL_RANGE_JPEG;

  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  return desc && (desc->flags & AV_PIX_FMT_FLAG_RGB);
}

bool VideoPicture::CompareDisplayMetadata(const VideoPicture& pic, bool presenceOnly) const
{
  if (this->hasDisplayMetadata != pic.hasDisplayMetadata)
    return false;

  // both this and pic not has display metadata (e.g. SDR video)
  // returns true because it is equal and there is no need to compare
  if (!pic.hasDisplayMetadata)
    return true;

  // The content is pushed live by the renderer
  if (presenceOnly)
    return true;

  // both this and pic has display metadata
  const auto& a = this->displayMetadata;
  const auto& b = pic.displayMetadata;
  if (a.has_primaries != b.has_primaries || a.has_luminance != b.has_luminance)
    return false;

  if (a.has_primaries)
  {
    for (int i = 0; i < 3; ++i)
    {
      for (int j = 0; j < 2; ++j)
      {
        if (a.display_primaries[i][j].num != b.display_primaries[i][j].num ||
            a.display_primaries[i][j].den != b.display_primaries[i][j].den)
          return false;
      }
    }
    for (int j = 0; j < 2; ++j)
    {
      if (a.white_point[j].num != b.white_point[j].num ||
          a.white_point[j].den != b.white_point[j].den)
        return false;
    }
  }

  if (a.has_luminance)
  {
    if (a.max_luminance.num != b.max_luminance.num || a.max_luminance.den != b.max_luminance.den ||
        a.min_luminance.num != b.min_luminance.num || a.min_luminance.den != b.min_luminance.den)
      return false;
  }

  return true;
}

bool VideoPicture::IsSameParams(const VideoPicture& pic, bool liveHDRMetadata) const
{
  return this->iWidth == pic.iWidth && this->iHeight == pic.iHeight &&
         this->iDisplayWidth == pic.iDisplayWidth && this->iDisplayHeight == pic.iDisplayHeight &&
         IsSameParamsExceptSize(pic, liveHDRMetadata);
}

bool VideoPicture::IsSameParamsExceptSize(const VideoPicture& pic, bool liveHDRMetadata) const
{
  return this->stereoMode == pic.stereoMode && this->color_primaries == pic.color_primaries &&
         this->color_transfer == pic.color_transfer && this->hdrType == pic.hdrType &&
         containerCrop == pic.containerCrop && CompareDisplayMetadata(pic, liveHDRMetadata);
}

bool VideoPicture::CompareLightMetadata(const VideoPicture& pic) const
{
  if (this->hasLightMetadata != pic.hasLightMetadata)
    return false;

  if (!pic.hasLightMetadata)
    return true;

  return this->lightMetadata.MaxCLL == pic.lightMetadata.MaxCLL &&
         this->lightMetadata.MaxFALL == pic.lightMetadata.MaxFALL;
}
