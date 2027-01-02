/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "FFmpegImage.h"

#include "ServiceBroker.h"
#include "cores/FFmpeg.h"
#include "guilib/Texture.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>

#if defined(HAVE_LCMS2)
#include <lcms2.h>
#endif

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace
{
// Read the frame size out of a JPEG's own header. The image demuxers leave codecpar
// dimensions unset and avformat_find_stream_info() would decode a whole frame to fill them in,
// which is the allocation we want to size correctly in the first place.
bool JpegDimensions(const uint8_t* data, size_t size, unsigned int& width, unsigned int& height)
{
  size_t pos = 2; // past the SOI marker
  while (pos + 4 <= size)
  {
    if (data[pos] != 0xFF)
    {
      pos++;
      continue;
    }
    const uint8_t marker = data[pos + 1];
    if (marker == 0xFF) // fill byte
    {
      pos++;
      continue;
    }
    pos += 2;
    // markers that carry no payload
    if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD9))
      continue;
    if (pos + 2 > size)
      return false;
    const size_t length = (static_cast<size_t>(data[pos]) << 8) | data[pos + 1];
    // SOF0..SOF15, less the three codes in that range that are not frame headers
    if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)
    {
      if (pos + 7 > size)
        return false;
      height = (static_cast<unsigned int>(data[pos + 3]) << 8) | data[pos + 4];
      width = (static_cast<unsigned int>(data[pos + 5]) << 8) | data[pos + 6];
      return width > 0 && height > 0;
    }
    if (length < 2)
      return false;
    pos += length;
  }
  return false;
}

constexpr size_t DISPLAY_MATRIX_SIZE = 9;
// by counter-clockwise quarter turns, unmirrored then mirrored
constexpr unsigned int ORIENTATIONS[2][4] = {{1, 8, 3, 6}, {2, 7, 4, 5}};

// EXIF orientation (1-8) of a display matrix, 0 if unknown
unsigned int OrientationFromDisplayMatrix(const int32_t* displayMatrix)
{
  std::array<int32_t, DISPLAY_MATRIX_SIZE> matrix{};
  std::copy_n(displayMatrix, matrix.size(), matrix.begin());

  // a negative determinant means the image is mirrored
  const bool flipped{static_cast<int64_t>(matrix[0]) * matrix[4] -
                         static_cast<int64_t>(matrix[1]) * matrix[3] <
                     0};
  if (flipped)
    av_display_matrix_flip(matrix.data(), 1, 0);

  const double rotation{av_display_rotation_get(matrix.data())};
  if (std::isnan(rotation))
    return 0;

  const int quarterTurns{(static_cast<int>(std::lround(rotation / 90.0)) % 4 + 4) % 4};
  return ORIENTATIONS[flipped ? 1 : 0][quarterTurns];
}

// decodes a single-packet still with a decoder of its own
bool DecodeStill(const AVCodecParameters* params, const AVPacket* pkt, AVFrame* frame)
{
  const AVCodec* codec{avcodec_find_decoder(params->codec_id)};
  if (!codec)
    return false;

  AVCodecContext* ctx{avcodec_alloc_context3(codec)};
  const bool decoded{ctx && avcodec_parameters_to_context(ctx, params) >= 0 &&
                     avcodec_open2(ctx, codec, nullptr) >= 0 &&
                     avcodec_send_packet(ctx, pkt) >= 0 && avcodec_send_packet(ctx, nullptr) >= 0 &&
                     avcodec_receive_frame(ctx, frame) >= 0};
  avcodec_free_context(&ctx);
  return decoded;
}

// black frame in the tile's pixel format; image overlays (iovl) need not be
// fully covered, and their fill colour is not applied
AVFrame* AllocCanvas(const AVFrame* tile, int width, int height)
{
  AVFrame* canvas{av_frame_alloc()};
  if (!canvas)
    return nullptr;

  canvas->format = tile->format;
  canvas->width = width;
  canvas->height = height;
  canvas->color_range = tile->color_range;
  canvas->color_primaries = tile->color_primaries;
  canvas->color_trc = tile->color_trc;
  canvas->colorspace = tile->colorspace;
  canvas->chroma_location = tile->chroma_location;
  // the first tile's ICC profile, in case the grid has none; FFmpeg exports the grid's since 8.0
  const AVFrameSideData* tileProfile{av_frame_get_side_data(tile, AV_FRAME_DATA_ICC_PROFILE)};
  AVFrameSideData* profile{
      tileProfile ? av_frame_new_side_data(canvas, AV_FRAME_DATA_ICC_PROFILE, tileProfile->size)
                  : nullptr};
  if (profile)
    std::memcpy(profile->data, tileProfile->data, tileProfile->size);
  if (av_frame_get_buffer(canvas, 0) < 0)
  {
    av_frame_free(&canvas);
    return nullptr;
  }

  const std::array<ptrdiff_t, 4> linesize{canvas->linesize[0], canvas->linesize[1],
                                          canvas->linesize[2], canvas->linesize[3]};
  av_image_fill_black(canvas->data, linesize.data(), static_cast<AVPixelFormat>(canvas->format),
                      canvas->color_range, width, height);
  return canvas;
}

// copies a tile to (x, y) of the canvas, clipped to the canvas
bool CopyTile(AVFrame* canvas, const AVFrame* tile, int x, int y)
{
  if (x < 0 || y < 0)
    return false;

  const int width{std::min(tile->width, canvas->width - x)};
  const int height{std::min(tile->height, canvas->height - y)};
  if (width <= 0 || height <= 0)
    return true;

  const auto format{static_cast<AVPixelFormat>(canvas->format)};
  const AVPixFmtDescriptor* desc{av_pix_fmt_desc_get(format)};
  for (int plane = 0; plane < av_pix_fmt_count_planes(format); ++plane)
  {
    const int shiftY{plane == 1 || plane == 2 ? desc->log2_chroma_h : 0};
    const int offset{av_image_get_linesize(format, x, plane)};
    const int rowBytes{av_image_get_linesize(format, canvas->width, plane)};
    const int tileBytes{av_image_get_linesize(format, width, plane)};
    if (offset < 0 || rowBytes < 0 || tileBytes < 0)
      return false;

    // odd offsets of subsampled planes round up, so clip to the plane
    const int top{AV_CEIL_RSHIFT(y, shiftY)};
    const int bytes{std::min(tileBytes, rowBytes - offset)};
    const int rows{
        std::min(AV_CEIL_RSHIFT(height, shiftY), AV_CEIL_RSHIFT(canvas->height, shiftY) - top)};
    if (bytes <= 0 || rows <= 0)
      continue;

    av_image_copy_plane(canvas->data[plane] + top * canvas->linesize[plane] + offset,
                        canvas->linesize[plane], tile->data[plane], tile->linesize[plane], bytes,
                        rows);
  }
  return true;
}

#if defined(HAVE_LCMS2)
// ICC profiles come from any image Kodi loads, so huge ones aren't parsed
constexpr size_t MAX_ICC_PROFILE_SIZE = 4 * 1024 * 1024;
// how far colorants (XYZ) and tone curves may be from sRGB's for a profile to count as sRGB
constexpr double SRGB_COLORANT_TOLERANCE = 0.002;
constexpr float SRGB_CURVE_TOLERANCE = 1.0f / 255;
constexpr int SRGB_CURVE_SAMPLES = 255;

using ColorProfile = std::unique_ptr<void, decltype(&cmsCloseProfile)>;
using ColorTransform = std::unique_ptr<void, decltype(&cmsDeleteTransform)>;

void LogColorError(cmsContext, cmsUInt32Number code, const char* text)
{
  CLog::Log(LOGDEBUG, "CFFmpegImage: lcms2 error {}: {}", code, text);
}

// its own context, apart from the global one VideoPlayer's color management changes.
// Never deleted: it lives as long as Kodi, so no image job can outlive it.
cmsContext ColorContext()
{
  static const cmsContext context{[]
                                  {
                                    cmsContext ctx{cmsCreateContext(nullptr, nullptr)};
                                    if (ctx)
                                      cmsSetLogErrorHandlerTHR(ctx, LogColorError);
                                    return ctx;
                                  }()};
  return context;
}

// sRGB's encoding of a linear value
float EncodeSRGB(float linear)
{
  return linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1 / 2.4f) - 0.055f;
}

// an RGB profile that converts to the profile connection space
bool IsRGBProfile(cmsHPROFILE profile)
{
  const cmsProfileClassSignature deviceClass{cmsGetDeviceClass(profile)};
  const cmsColorSpaceSignature pcs{cmsGetPCS(profile)};
  return cmsGetColorSpace(profile) == cmsSigRgbData &&
         (pcs == cmsSigXYZData || pcs == cmsSigLabData) &&
         (deviceClass == cmsSigInputClass || deviceClass == cmsSigDisplayClass ||
          deviceClass == cmsSigOutputClass || deviceClass == cmsSigColorSpaceClass);
}

// sRGB's tone curve. Sampled at every 8-bit code value, as v2 profiles store curves as tables and
// v4 ones as parameters, and compared once encoded as sRGB, so within a code value or so.
bool IsSRGBCurve(const cmsToneCurve* curve)
{
  for (int i = 0; i <= SRGB_CURVE_SAMPLES; ++i)
  {
    const float x{static_cast<float>(i) / SRGB_CURVE_SAMPLES};
    if (std::abs(EncodeSRGB(cmsEvalToneCurveFloat(curve, x)) - x) > SRGB_CURVE_TOLERANCE)
      return false;
  }
  return true;
}

// lcms2 converts with the profile's LUT rather than its matrix and curves when it has one
bool IsMatrixProfile(cmsHPROFILE profile)
{
  return cmsIsMatrixShaper(profile) && !cmsIsTag(profile, cmsSigDToB1Tag) &&
         !cmsIsTag(profile, cmsSigAToB1Tag) && !cmsIsTag(profile, cmsSigAToB0Tag);
}

// a matrix/curve profile with sRGB's colorants and tone curves, so the pixels are already sRGB
bool IsSRGB(cmsHPROFILE profile, cmsHPROFILE srgb)
{
  if (!IsMatrixProfile(profile))
    return false;

  static constexpr std::array<std::pair<cmsTagSignature, cmsTagSignature>, 3> channels{
      {{cmsSigRedColorantTag, cmsSigRedTRCTag},
       {cmsSigGreenColorantTag, cmsSigGreenTRCTag},
       {cmsSigBlueColorantTag, cmsSigBlueTRCTag}}};
  for (const auto& [colorantTag, curveTag] : channels)
  {
    const auto* colorant{static_cast<const cmsCIEXYZ*>(cmsReadTag(profile, colorantTag))};
    const auto* srgbColorant{static_cast<const cmsCIEXYZ*>(cmsReadTag(srgb, colorantTag))};
    const auto* curve{static_cast<const cmsToneCurve*>(cmsReadTag(profile, curveTag))};
    if (!colorant || !srgbColorant || !curve)
      return false;

    if (std::abs(colorant->X - srgbColorant->X) > SRGB_COLORANT_TOLERANCE ||
        std::abs(colorant->Y - srgbColorant->Y) > SRGB_COLORANT_TOLERANCE ||
        std::abs(colorant->Z - srgbColorant->Z) > SRGB_COLORANT_TOLERANCE || !IsSRGBCurve(curve))
      return false;
  }
  return true;
}

// convert RGB32 pixels from the frame's ICC profile to sRGB, in place
void ConvertToSRGB(
    const AVFrame* frame, uint8_t* pixels, unsigned int width, unsigned int height, int linesize)
{
  const AVFrameSideData* sideData{av_frame_get_side_data(frame, AV_FRAME_DATA_ICC_PROFILE)};
  if (!sideData || sideData->size == 0 || sideData->size > MAX_ICC_PROFILE_SIZE)
    return;

  const cmsContext context{ColorContext()};
  if (!context)
    return;

  const ColorProfile profile{cmsOpenProfileFromMemTHR(context, sideData->data,
                                                      static_cast<cmsUInt32Number>(sideData->size)),
                             cmsCloseProfile};
  if (!profile || !IsRGBProfile(profile.get()))
    return;

  // one per call: lcms2 caches tags inside a profile, so it can't be shared between image jobs
  const ColorProfile srgb{cmsCreate_sRGBProfileTHR(context), cmsCloseProfile};
  if (!srgb || IsSRGB(profile.get(), srgb.get()))
    return;

  // RGB32 is BGRA in memory on little-endian systems and ARGB on big-endian ones.
  // Matrix/curve profiles have a single rendering, so relative colorimetric, without the black
  // point compensation lcms2 adds to perceptual for v4 profiles.
  constexpr cmsUInt32Number format{AV_PIX_FMT_RGB32 == AV_PIX_FMT_BGRA ? TYPE_BGRA_8 : TYPE_ARGB_8};
  const ColorTransform transform{cmsCreateTransformTHR(context, profile.get(), format, srgb.get(),
                                                       format, INTENT_RELATIVE_COLORIMETRIC,
                                                       cmsFLAGS_COPY_ALPHA),
                                 cmsDeleteTransform};
  if (!transform)
    return;

  const auto stride{static_cast<cmsUInt32Number>(linesize)};
  cmsDoTransformLineStride(transform.get(), pixels, pixels, width, height, stride, stride, 0, 0);
}

// how far a matrix profile's colorants may add up from the D50 white of the PCS
constexpr double D50_WHITE_TOLERANCE = 0.01;

// rows X, Y, Z; columns red, green, blue
using Matrix3 = std::array<std::array<double, 3>, 3>;

std::optional<Matrix3> ColorantsOf(cmsHPROFILE profile)
{
  static constexpr std::array<cmsTagSignature, 3> tags{cmsSigRedColorantTag, cmsSigGreenColorantTag,
                                                       cmsSigBlueColorantTag};
  Matrix3 m{};
  for (size_t c = 0; c < tags.size(); ++c)
  {
    const auto* xyz{static_cast<const cmsCIEXYZ*>(cmsReadTag(profile, tags[c]))};
    if (!xyz)
      return {};
    m[0][c] = xyz->X;
    m[1][c] = xyz->Y;
    m[2][c] = xyz->Z;
  }
  return m;
}

std::optional<Matrix3> Inverse(const Matrix3& m)
{
  const double det{m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                   m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                   m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])};
  if (std::abs(det) < 1e-9)
    return {};
  Matrix3 inv{};
  for (size_t r = 0; r < 3; ++r)
  {
    for (size_t c = 0; c < 3; ++c)
    {
      // cofactor of (c, r), so the transpose of the cofactor matrix
      const size_t r1{(c + 1) % 3};
      const size_t r2{(c + 2) % 3};
      const size_t c1{(r + 1) % 3};
      const size_t c2{(r + 2) % 3};
      inv[r][c] = (m[r1][c1] * m[r2][c2] - m[r1][c2] * m[r2][c1]) / det;
    }
  }
  return inv;
}

// the matrix from a matrix profile's linear RGB to linear BT.2020. Both sets of colorants are
// D50-adapted in the PCS, BT.2020's by lcms2 the same way, so white maps to white.
std::optional<ImageColorMatrix> ToBT2020(cmsContext context, cmsHPROFILE profile)
{
  if (!IsMatrixProfile(profile))
    return {};

  const std::optional<Matrix3> source{ColorantsOf(profile)};
  if (!source)
    return {};

  // old v2 profiles can carry colorants that aren't adapted to D50
  const cmsCIEXYZ* d50{cmsD50_XYZ()};
  const std::array<double, 3> white{d50->X, d50->Y, d50->Z};
  for (size_t r = 0; r < 3; ++r)
  {
    if (std::abs((*source)[r][0] + (*source)[r][1] + (*source)[r][2] - white[r]) >
        D50_WHITE_TOLERANCE)
      return {};
  }

  const cmsCIExyY d65{0.3127, 0.3290, 1.0};
  const cmsCIExyYTRIPLE primaries{{0.708, 0.292, 1.0}, {0.170, 0.797, 1.0}, {0.131, 0.046, 1.0}};
  cmsToneCurve* linear{cmsBuildGamma(context, 1.0)};
  if (!linear)
    return {};
  cmsToneCurve* const curves[3]{linear, linear, linear};
  const ColorProfile bt2020{cmsCreateRGBProfileTHR(context, &d65, &primaries, curves),
                            cmsCloseProfile};
  cmsFreeToneCurve(linear);
  if (!bt2020)
    return {};

  const std::optional<Matrix3> target{ColorantsOf(bt2020.get())};
  const std::optional<Matrix3> toTarget{target ? Inverse(*target) : std::nullopt};
  if (!toTarget)
    return {};

  ImageColorMatrix matrix{};
  for (size_t r = 0; r < 3; ++r)
  {
    for (size_t c = 0; c < 3; ++c)
    {
      double sum{0.0};
      for (size_t k = 0; k < 3; ++k)
        sum += (*toTarget)[r][k] * (*source)[k][c];
      matrix[c * 3 + r] = static_cast<float>(sum);
    }
  }
  return matrix;
}

// give RGB32 pixels sRGB's tone curve in place of the profile's, keeping its primaries
bool ToSRGBCurves(
    cmsHPROFILE profile, uint8_t* pixels, unsigned int width, unsigned int height, int linesize)
{
  static constexpr std::array<cmsTagSignature, 3> tags{cmsSigRedTRCTag, cmsSigGreenTRCTag,
                                                       cmsSigBlueTRCTag};
  // where red, green and blue are in a pixel
  constexpr std::array<size_t, 3> offsets{AV_PIX_FMT_RGB32 == AV_PIX_FMT_BGRA
                                              ? std::array<size_t, 3>{2, 1, 0}
                                              : std::array<size_t, 3>{1, 2, 3}};

  std::array<std::array<uint8_t, 256>, 3> luts{};
  bool unchanged{true};
  for (size_t c = 0; c < tags.size(); ++c)
  {
    const auto* curve{static_cast<const cmsToneCurve*>(cmsReadTag(profile, tags[c]))};
    if (!curve)
      return false;
    const bool srgb{IsSRGBCurve(curve)};
    unchanged = unchanged && srgb;
    for (int v = 0; v < 256; ++v)
    {
      const float x{static_cast<float>(v) / 255};
      const float y{srgb ? x : EncodeSRGB(cmsEvalToneCurveFloat(curve, x))};
      luts[c][v] = static_cast<uint8_t>(std::lround(std::clamp(y, 0.0f, 1.0f) * 255));
    }
  }
  if (unchanged)
    return true;

  for (unsigned int y = 0; y < height; ++y)
  {
    uint8_t* pixel{pixels + static_cast<size_t>(y) * static_cast<size_t>(linesize)};
    for (unsigned int x = 0; x < width; ++x, pixel += 4)
    {
      for (size_t c = 0; c < offsets.size(); ++c)
        pixel[offsets[c]] = luts[c][pixel[offsets[c]]];
    }
  }
  return true;
}

// keep the primaries of RGB32 pixels with a matrix profile, give them sRGB's tone curve and
// return the matrix to BT.2020; nothing changes when there's no such profile
std::optional<ImageColorMatrix> KeepGamut(
    const AVFrame* frame, uint8_t* pixels, unsigned int width, unsigned int height, int linesize)
{
  const AVFrameSideData* sideData{av_frame_get_side_data(frame, AV_FRAME_DATA_ICC_PROFILE)};
  if (!sideData || sideData->size == 0 || sideData->size > MAX_ICC_PROFILE_SIZE)
    return {};

  const cmsContext context{ColorContext()};
  if (!context)
    return {};

  const ColorProfile profile{cmsOpenProfileFromMemTHR(context, sideData->data,
                                                      static_cast<cmsUInt32Number>(sideData->size)),
                             cmsCloseProfile};
  if (!profile || !IsRGBProfile(profile.get()))
    return {};

  const ColorProfile srgb{cmsCreate_sRGBProfileTHR(context), cmsCloseProfile};
  if (!srgb || IsSRGB(profile.get(), srgb.get()))
    return {};

  const std::optional<ImageColorMatrix> matrix{ToBT2020(context, profile.get())};
  if (!matrix || !ToSRGBCurves(profile.get(), pixels, width, height, linesize))
    return {};
  return matrix;
}
#endif

const AVStream* GetGroupStream(const AVStreamGroup* group, unsigned int idx)
{
#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(63, 10, 100)
  if (idx >= group->nb_entries || group->entries[idx]->type != AV_STREAM_GROUP_ENTRY_STREAM)
    return nullptr;
  return group->entries[idx]->stream;
#else
  return idx < group->nb_streams ? group->streams[idx] : nullptr;
#endif
}
} // namespace

Frame::Frame(const Frame& src) :
  m_delay(src.m_delay),
  m_imageSize(src.m_imageSize),
  m_height(src.m_height),
  m_width(src.m_width)
{
  if (src.m_pImage)
  {
    m_pImage = (unsigned char*) av_malloc(m_imageSize);
    memcpy(m_pImage, src.m_pImage, m_imageSize);
  }
}

Frame::~Frame()
{
  av_free(m_pImage);
  m_pImage = nullptr;
}

struct ThumbDataManagement
{
  uint8_t* intermediateBuffer = nullptr; // gets av_alloced
  AVFrame* frame_input = nullptr;
  AVFrame* frame_temporary = nullptr;
  SwsContext* sws = nullptr;
  AVCodecContext* avOutctx = nullptr;
  const AVCodec* codec = nullptr;
  ~ThumbDataManagement()
  {
    av_free(intermediateBuffer);
    intermediateBuffer = nullptr;
    av_frame_free(&frame_input);
    frame_input = nullptr;
    av_frame_free(&frame_temporary);
    frame_temporary = nullptr;
    avcodec_free_context(&avOutctx);
    avOutctx = nullptr;
    sws_freeContext(sws);
    sws = nullptr;
  }
};

// valid positions are including 0 (start of buffer)
// and bufferSize -1 last data point
static inline size_t Clamp(int64_t newPosition, size_t bufferSize)
{
  return std::min(std::max((int64_t) 0, newPosition), (int64_t) (bufferSize -1));
}

static int mem_file_read(void *h, uint8_t* buf, int size)
{
  if (size < 0)
    return -1;

  MemBuffer* mbuf = static_cast<MemBuffer*>(h);
  int64_t unread = mbuf->size - mbuf->pos;
  if (unread <= 0)
    return AVERROR_EOF;

  size_t tocopy = std::min((size_t)size, (size_t)unread);
  memcpy(buf, mbuf->data + mbuf->pos, tocopy);
  mbuf->pos += tocopy;
  return static_cast<int>(tocopy);
}

static int64_t mem_file_seek(void *h, int64_t pos, int whence)
{
  MemBuffer* mbuf = static_cast<MemBuffer*>(h);
  if (whence == AVSEEK_SIZE)
    return mbuf->size;

  // we want to ignore the AVSEEK_FORCE flag and therefore mask it away
  whence &= ~AVSEEK_FORCE;

  if (whence == SEEK_SET)
  {
    mbuf->pos = Clamp(pos, mbuf->size);
  }
  else if (whence == SEEK_CUR)
  {
    mbuf->pos = Clamp(((int64_t)mbuf->pos) + pos, mbuf->size);
  }
  else
    CLog::LogF(LOGERROR, "Unknown seek mode: {}", whence);

  return mbuf->pos;
}

CFFmpegImage::CFFmpegImage(const std::string& strMimeType) : m_strMimeType(strMimeType)
{
  m_hasAlpha = false;
  m_pFrame = nullptr;
  m_outputBuffer = nullptr;
}

CFFmpegImage::~CFFmpegImage()
{
  av_frame_free(&m_pFrame);
  // someone could have forgotten to call us
  CleanupLocalOutputBuffer();
  if (m_fctx)
  {
    avcodec_free_context(&m_codec_ctx);
    avformat_close_input(&m_fctx);
  }
  if (m_ioctx)
    FreeIOCtx(&m_ioctx);

  m_buf.data = nullptr;
  m_buf.pos = 0;
  m_buf.size = 0;
}

bool CFFmpegImage::LoadImageFromMemory(unsigned char* buffer, unsigned int bufSize,
                                      unsigned int width, unsigned int height)
{
  m_maxWidth = width;
  m_maxHeight = height;

  if (!Initialize(buffer, bufSize))
  {
    //log
    return false;
  }

  av_frame_free(&m_pFrame);
  m_pFrame = ExtractFrame();

  // The decoder refuses some JPEGs at a reduced size, such as lossless ones
  if (!m_pFrame && m_codec_ctx && m_codec_ctx->lowres > 0)
  {
    avcodec_free_context(&m_codec_ctx);
    avformat_close_input(&m_fctx);
    FreeIOCtx(&m_ioctx);
    m_maxWidth = 0;
    m_maxHeight = 0;
    if (!Initialize(buffer, bufSize))
      return false;
    m_pFrame = ExtractFrame();
  }

  return !(m_pFrame == nullptr);
}

bool CFFmpegImage::Initialize(unsigned char* buffer, size_t bufSize)
{
  int bufferSize = 4096;
  uint8_t* fbuffer = (uint8_t*)av_malloc(bufferSize + AV_INPUT_BUFFER_PADDING_SIZE);
  if (!fbuffer)
  {
    CLog::LogF(LOGERROR, "Could not allocate buffer");
    return false;
  }
  m_buf.data = buffer;
  m_buf.size = bufSize;
  m_buf.pos = 0;

  m_ioctx = avio_alloc_context(fbuffer, bufferSize, 0, &m_buf,
    mem_file_read, NULL, mem_file_seek);

  if (!m_ioctx)
  {
    av_free(fbuffer);
    CLog::LogF(LOGERROR, "Could not allocate AVIOContext");
    return false;
  }

  // signal to ffmepg this is not streaming protocol
  m_ioctx->max_packet_size = bufferSize;

  m_fctx = avformat_alloc_context();
  if (!m_fctx)
  {
    FreeIOCtx(&m_ioctx);
    CLog::LogF(LOGERROR, "Could not allocate AVFormatContext");
    return false;
  }

  m_fctx->pb = m_ioctx;

  // Some clients have pngs saved as jpeg or ask us for png but are jpeg
  // mythv throws all mimetypes away and asks us with application/octet-stream
  // this is poor man's fallback to at least identify the most important formats
  constexpr uint8_t jpegHeader[] = {0xFF, 0xD8, 0xFF};
  constexpr uint8_t pngHeader[] = {0x89, 'P', 'N', 'G'};
  constexpr uint8_t tiffLEHeader[] = {'I', 'I', '*', '\0'};
  constexpr uint8_t tiffBEHeader[] = {'M', 'M', '\0', '*'};
  constexpr uint8_t webpHeader1[] = {'R', 'I', 'F', 'F'};
  constexpr uint8_t webpHeader2[] = {'W', 'E', 'B', 'P'};
  const bool is_jpeg = (bufSize > 2 && std::memcmp(buffer, jpegHeader, sizeof(jpegHeader)) == 0);
  const bool is_png = (bufSize > 3 && std::memcmp(buffer, pngHeader, sizeof(pngHeader)) == 0);
  const bool is_tiff =
      (bufSize > 3 && (std::memcmp(buffer, tiffLEHeader, sizeof(tiffLEHeader)) == 0 ||
                       std::memcmp(buffer, tiffBEHeader, sizeof(tiffBEHeader)) == 0));
  const bool is_webp =
      (bufSize > 11 && std::memcmp(buffer, webpHeader1, sizeof(webpHeader1)) == 0 &&
       std::memcmp(buffer + 8, webpHeader2, sizeof(webpHeader2)) == 0);

  // See Github #19113
#if LIBAVCODEC_VERSION_MAJOR < 60
  constexpr char jpegFormat[] = "image2";
#else
  constexpr char jpegFormat[] = "jpeg_pipe";
#endif

  const AVInputFormat* inp = nullptr;
  if (is_jpeg)
    inp = av_find_input_format(jpegFormat);
  else if (m_strMimeType == "image/apng")
    inp = av_find_input_format("apng");
  else if (is_png)
    inp = av_find_input_format("png_pipe");
  else if (is_tiff)
    inp = av_find_input_format("tiff_pipe");
  else if (is_webp)
    inp = av_find_input_format("webp_pipe");
  else if (m_strMimeType == "image/jp2")
    inp = av_find_input_format("j2k_pipe");
  // brute force parse if above check already failed
  else if (m_strMimeType == "image/webp")
    inp = av_find_input_format("webp_pipe");
  else if (m_strMimeType == "image/jpeg" || m_strMimeType == "image/jpg")
    inp = av_find_input_format(jpegFormat);
  else if (m_strMimeType == "image/png")
    inp = av_find_input_format("png_pipe");
  else if (m_strMimeType == "image/tiff")
    inp = av_find_input_format("tiff_pipe");
  else if (m_strMimeType == "image/gif")
    inp = av_find_input_format("gif");
  else if (m_strMimeType == "image/avif")
    inp = av_find_input_format("avif");
  else if (m_strMimeType == "image/heif" || m_strMimeType == "image/heic")
    inp = av_find_input_format("heic");

  if (avformat_open_input(&m_fctx, NULL, inp, NULL) < 0)
  {
    CLog::Log(LOGERROR, "Could not find suitable input format: {}", m_strMimeType);
    avformat_close_input(&m_fctx);
    FreeIOCtx(&m_ioctx);
    return false;
  }

  if (m_fctx->nb_streams <= 0)
  {
    avformat_close_input(&m_fctx);
    FreeIOCtx(&m_ioctx);
    return false;
  }

  // HEIF and AVIF store large pictures as a grid of separately coded tiles
  for (unsigned int i = 0; i < m_fctx->nb_stream_groups; ++i)
  {
    const AVStreamGroup* group = m_fctx->stream_groups[i];
    if (group->type == AV_STREAM_GROUP_PARAMS_TILE_GRID &&
        (group->disposition & AV_DISPOSITION_DEFAULT))
    {
      m_tileGrid = group;
      return true;
    }
  }

  // prefer the primary picture of HEIF and AVIF, else the first video stream
  int primary{-1};
  int firstVideo{-1};
  for (unsigned int i = 0; i < m_fctx->nb_streams && primary < 0; ++i)
  {
    const AVStream* stream = m_fctx->streams[i];
    if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
      continue;
    if (firstVideo < 0)
      firstVideo = static_cast<int>(i);
    if (stream->disposition & AV_DISPOSITION_DEFAULT)
      primary = static_cast<int>(i);
  }
  m_streamIndex = primary >= 0 ? primary : std::max(firstVideo, 0);

  AVCodecParameters* codec_params = m_fctx->streams[m_streamIndex]->codecpar;
  const AVCodec* codec = avcodec_find_decoder(codec_params->codec_id);
  m_codec_ctx = avcodec_alloc_context3(codec);
  if (!m_codec_ctx)
  {
    avformat_close_input(&m_fctx);
    FreeIOCtx(&m_ioctx);
    return false;
  }

  if (avcodec_parameters_to_context(m_codec_ctx, codec_params) < 0)
  {
    avformat_close_input(&m_fctx);
    avcodec_free_context(&m_codec_ctx);
    FreeIOCtx(&m_ioctx);
    return false;
  }

  // Nothing bounds the size of the file we were handed, and decoding more pixels than the
  // caller can use costs memory that scaling afterwards cannot give back. Decoding at a
  // reduced size is the only point at which that cost can be avoided rather than merely
  // hidden, and it needs the dimensions before the frame is decoded.
  if (is_jpeg)
    JpegDimensions(buffer, bufSize, m_sourceWidth, m_sourceHeight);

  if (codec && m_maxWidth > 0 && m_maxHeight > 0 && m_sourceWidth > 0 && m_sourceHeight > 0)
  {
    // The caller scales the image down to fit its own maximum, so everything decoded above
    // that size is read and thrown away. Pre-reduce by the largest power of two that stays
    // at or above it, which costs no detail the caller would have kept.
    const unsigned int ratio = std::max(m_sourceWidth / m_maxWidth, m_sourceHeight / m_maxHeight);
    int lowres = 0;
    while (lowres < codec->max_lowres && (1U << (lowres + 1)) <= ratio)
      lowres++;
    m_codec_ctx->lowres = lowres;
  }

  if (avcodec_open2(m_codec_ctx, codec, NULL) < 0)
  {
    avformat_close_input(&m_fctx);
    avcodec_free_context(&m_codec_ctx);
    FreeIOCtx(&m_ioctx);
    return false;
  }

  return true;
}

AVFrame* CFFmpegImage::ExtractFrame()
{
  if (!m_fctx || (!m_tileGrid && !m_fctx->streams[m_streamIndex]))
  {
    CLog::LogF(LOGERROR, "No valid format context or stream");
    return nullptr;
  }

  AVFrame* frame = m_tileGrid ? ExtractTileGridFrame() : ExtractStreamFrame();
  if (!frame)
    return nullptr;

  m_height = frame->height;
  m_width = frame->width;
  m_originalWidth = m_sourceWidth > 0 ? m_sourceWidth : m_width;
  m_originalHeight = m_sourceHeight > 0 ? m_sourceHeight : m_height;

  const AVPixFmtDescriptor* pixDescriptor =
      av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
  if (pixDescriptor &&
      ((pixDescriptor->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_PAL)) != 0))
    m_hasAlpha = true;

  AVDictionary* dic = frame->metadata;
  AVDictionaryEntry* entry = NULL;
  if (dic)
  {
    entry = av_dict_get(dic, "Orientation", NULL, AV_DICT_MATCH_CASE);
    if (entry && entry->value)
    {
      int orientation = atoi(entry->value);
      // only values between including 0 and including 8
      // http://sylvana.net/jpegcrop/exif_orientation.html
      if (orientation >= 0 && orientation <= 8)
        m_orientation = (unsigned int)orientation;
    }
  }

  // FFmpeg 8.1 and later only report the EXIF orientation as a display matrix
  if (m_orientation == 0)
  {
    const AVFrameSideData* sideData{av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX)};
    if (sideData && sideData->size >= sizeof(int32_t) * DISPLAY_MATRIX_SIZE)
      m_orientation =
          OrientationFromDisplayMatrix(reinterpret_cast<const int32_t*>(sideData->data));
  }

  return frame;
}

AVFrame* CFFmpegImage::ExtractStreamFrame()
{
  AVPacket pkt;
  AVFrame* frame = av_frame_alloc();
  int frame_decoded = -1;
  int ret = AVERROR(EAGAIN);
  while (ret == AVERROR(EAGAIN))
  {
    if (frame_decoded == 0)
      av_packet_unref(&pkt);

    ret = av_read_frame(m_fctx, &pkt);
    if (ret < 0)
    {
      CLog::Log(LOGDEBUG, "Error [{}] while reading frame: {}", ret, strerror(AVERROR(ret)));
      av_frame_free(&frame);
      av_packet_unref(&pkt);
      return nullptr;
    }

    // HEIF thumbnails and auxiliary images come as further streams
    if (pkt.stream_index != m_streamIndex)
    {
      av_packet_unref(&pkt);
      ret = AVERROR(EAGAIN);
      continue;
    }

    ret = DecodeFFmpegFrame(m_codec_ctx, frame, &frame_decoded, &pkt);
  }
  if (ret < 0 || frame_decoded == 0 || !frame)
  {
    CLog::Log(LOGDEBUG, "Error [{}] while decoding frame: {}", ret, strerror(AVERROR(ret)));
    av_frame_free(&frame);
    av_packet_unref(&pkt);
    return nullptr;
  }
  //we need milliseconds

#if LIBAVCODEC_VERSION_MAJOR < 60
  frame->pkt_duration = av_rescale_q(frame->pkt_duration, m_fctx->streams[m_streamIndex]->time_base,
                                     AVRational{1, 1000});
#else
  frame->duration =
      av_rescale_q(frame->duration, m_fctx->streams[m_streamIndex]->time_base, AVRational{1, 1000});
#endif

  av_packet_unref(&pkt);

  return frame;
}

AVFrame* CFFmpegImage::ExtractTileGridFrame()
{
  const AVStreamGroupTileGrid* grid = m_tileGrid->params.tile_grid;
  CLog::LogF(LOGDEBUG, "Decoding a grid of {} tiles to {}x{}", grid->nb_tiles, grid->width,
             grid->height);

  // the demuxer does not check these against the coded size
  if (grid->nb_tiles == 0 || grid->coded_width <= 0 || grid->coded_height <= 0 ||
      grid->horizontal_offset < 0 || grid->vertical_offset < 0 || grid->width <= 0 ||
      grid->height <= 0 || grid->width > grid->coded_width - grid->horizontal_offset ||
      grid->height > grid->coded_height - grid->vertical_offset)
  {
    CLog::LogF(LOGERROR, "Invalid tile grid geometry");
    return nullptr;
  }

  // FFmpeg 7.x gives a tile's number here, not its stream's, so a tile used twice runs past them
  for (unsigned int i = 0; i < grid->nb_tiles; ++i)
  {
    if (!GetGroupStream(m_tileGrid, grid->offsets[i].idx))
    {
      CLog::LogF(LOGERROR, "Tile {} refers to missing stream {}", i, grid->offsets[i].idx);
      return nullptr;
    }
  }

  AVPacket* pkt = av_packet_alloc();
  AVFrame* tile = av_frame_alloc();
  AVFrame* canvas = nullptr;
  unsigned int placed = 0;
  bool failed = !pkt || !tile;

  while (!failed && placed < grid->nb_tiles && av_read_frame(m_fctx, pkt) >= 0)
  {
    bool decoded = false;
    // a tile may be placed more than once
    for (unsigned int i = 0; !failed && i < grid->nb_tiles; ++i)
    {
      const AVStream* stream = GetGroupStream(m_tileGrid, grid->offsets[i].idx);
      if (stream->index != pkt->stream_index)
        continue;

      if (!decoded)
      {
        decoded = DecodeStill(stream->codecpar, pkt, tile);
        if (decoded && !canvas)
          canvas = AllocCanvas(tile, grid->coded_width, grid->coded_height);
        failed = !decoded || !canvas || tile->format != canvas->format;
      }
      failed =
          failed || !CopyTile(canvas, tile, grid->offsets[i].horizontal, grid->offsets[i].vertical);
      if (failed)
        CLog::LogF(LOGERROR, "Could not decode or place tile stream {}", stream->index);
      else
        placed++;
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  av_frame_free(&tile);

  if (failed || placed < grid->nb_tiles)
  {
    CLog::LogF(LOGERROR, "Could only decode {} of {} tiles", placed, grid->nb_tiles);
    av_frame_free(&canvas);
    return nullptr;
  }

  canvas->crop_left = grid->horizontal_offset;
  canvas->crop_top = grid->vertical_offset;
  canvas->crop_right = grid->coded_width - grid->width - grid->horizontal_offset;
  canvas->crop_bottom = grid->coded_height - grid->height - grid->vertical_offset;
  if (av_frame_apply_cropping(canvas, AV_FRAME_CROP_UNALIGNED) < 0)
  {
    CLog::LogF(LOGERROR, "Invalid tile grid cropping");
    av_frame_free(&canvas);
    return nullptr;
  }

#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(61, 9, 100)
#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(63, 10, 100)
  const AVPacketSideData* gridSideData{m_tileGrid->coded_side_data};
  const int gridSideDataCount{m_tileGrid->nb_coded_side_data};
#else
  const AVPacketSideData* gridSideData{grid->coded_side_data};
  const int gridSideDataCount{grid->nb_coded_side_data};
#endif

  // irot/imir of a grid apply to the grid, not its tiles
  const AVPacketSideData* sideData{
      av_packet_side_data_get(gridSideData, gridSideDataCount, AV_PKT_DATA_DISPLAYMATRIX)};
  AVFrameSideData* matrix{
      sideData ? av_frame_new_side_data(canvas, AV_FRAME_DATA_DISPLAYMATRIX, sideData->size)
               : nullptr};
  if (matrix)
    std::memcpy(matrix->data, sideData->data, sideData->size);

  // the grid's own ICC profile describes the picture, so it wins over the tiles'
  const AVPacketSideData* gridProfile{
      av_packet_side_data_get(gridSideData, gridSideDataCount, AV_PKT_DATA_ICC_PROFILE)};
  if (gridProfile)
  {
    av_frame_remove_side_data(canvas, AV_FRAME_DATA_ICC_PROFILE);
    AVFrameSideData* profile{
        av_frame_new_side_data(canvas, AV_FRAME_DATA_ICC_PROFILE, gridProfile->size)};
    if (profile)
      std::memcpy(profile->data, gridProfile->data, gridProfile->size);
  }
#endif

  return canvas;
}

AVPixelFormat CFFmpegImage::ConvertFormats(AVFrame* frame)
{
  switch (frame->format) {
  case AV_PIX_FMT_YUVJ420P:
    return AV_PIX_FMT_YUV420P;
    break;
  case AV_PIX_FMT_YUVJ422P:
    return AV_PIX_FMT_YUV422P;
    break;
  case AV_PIX_FMT_YUVJ444P:
    return AV_PIX_FMT_YUV444P;
    break;
  case AV_PIX_FMT_YUVJ440P:
    return AV_PIX_FMT_YUV440P;
  default:
    return static_cast<AVPixelFormat>(frame->format);
    break;
  }
}

void CFFmpegImage::FreeIOCtx(AVIOContext** ioctx)
{
  av_freep(&((*ioctx)->buffer));
  av_freep(ioctx);
}

bool CFFmpegImage::IsGreyscale() const
{
  // ConvertToSRGB() needs colour pixels
  return m_pFrame && m_pFrame->format == AV_PIX_FMT_GRAY8 &&
         !av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_ICC_PROFILE);
}

bool CFFmpegImage::Decode(unsigned char * const pixels, unsigned int width, unsigned int height,
                          unsigned int pitch, unsigned int format)
{
  const bool greyscale = format == XB_FMT_A8 && IsGreyscale();
  if (m_width == 0 || m_height == 0 || (format != XB_FMT_A8R8G8B8 && !greyscale))
    return false;

  if (pixels == nullptr)
  {
    CLog::Log(LOGERROR, "{} - No valid buffer pointer (nullptr) passed", __FUNCTION__);
    return false;
  }

  if (!m_pFrame || !m_pFrame->data[0])
  {
    CLog::LogF(LOGERROR, "AVFrame member not allocated");
    return false;
  }

  return DecodeFrame(m_pFrame, width, height, pitch, pixels,
                     greyscale ? AV_PIX_FMT_GRAY8 : AV_PIX_FMT_RGB32);
}

int CFFmpegImage::EncodeFFmpegFrame(AVCodecContext *avctx, AVPacket *pkt, int *got_packet, AVFrame *frame)
{
  int ret;

  *got_packet = 0;

  ret = avcodec_send_frame(avctx, frame);
  if (ret < 0)
    return ret;

  ret = avcodec_receive_packet(avctx, pkt);
  if (!ret)
    *got_packet = 1;

  if (ret == AVERROR(EAGAIN))
    return 0;

  return ret;
}

int CFFmpegImage::DecodeFFmpegFrame(AVCodecContext *avctx, AVFrame *frame, int *got_frame, AVPacket *pkt)
{
  int ret;

  *got_frame = 0;

  if (pkt)
  {
    ret = avcodec_send_packet(avctx, pkt);
    // In particular, we don't expect AVERROR(EAGAIN), because we read all
    // decoded frames with avcodec_receive_frame() until done.
    if (ret < 0)
      return ret;
  }

  ret = avcodec_receive_frame(avctx, frame);
  if (ret < 0 && ret != AVERROR_EOF)
    return ret;
  if (ret >= 0) // static code analysers would complain
    *got_frame = 1;

  return 0;
}

bool CFFmpegImage::DecodeFrame(AVFrame* frame,
                               unsigned int width,
                               unsigned int height,
                               unsigned int pitch,
                               unsigned char* const pixels,
                               AVPixelFormat outFormat)
{
  if (pixels == nullptr)
  {
    CLog::Log(LOGERROR, "{} - No valid buffer pointer (nullptr) passed", __FUNCTION__);
    return false;
  }

  AVFrame* pictureRGB = av_frame_alloc();
  if (!pictureRGB)
  {
    CLog::LogF(LOGERROR, "AVFrame could not be allocated");
    return false;
  }

  // we align on 16 as the input provided by the Texture also aligns the buffer size to 16
  int size = av_image_fill_arrays(pictureRGB->data, pictureRGB->linesize, NULL, outFormat, width,
                                  height, 16);
  if (size < 0)
  {
    CLog::LogF(LOGERROR, "Could not allocate AVFrame member with {} x {} pixels", width, height);
    av_frame_free(&pictureRGB);
    return false;
  }

  bool needsCopy = false;
  int pixelsSize = pitch * height;
  bool aligned = (((uintptr_t)(const void *)(pixels)) % (32) == 0);
  if (!aligned)
    CLog::Log(LOGDEBUG, "Alignment of external buffer is not suitable for ffmpeg intrinsics - please fix your malloc");

  if (aligned && size == pixelsSize && (int)pitch == pictureRGB->linesize[0])
  {
    // We can use the pixels buffer directly
    pictureRGB->data[0] = pixels;
  }
  else
  {
    // We need an extra buffer and copy it manually afterwards
    pictureRGB->format = outFormat;
    pictureRGB->width = width;
    pictureRGB->height = height;
    // let av_frame_get_buffer choose an aligned stride instead of the one from av_image_fill_arrays
    std::ranges::fill(pictureRGB->linesize, 0);
    // we copy the data manually later so give a chance to intrinsics (e.g. mmx, neon)
    if (av_frame_get_buffer(pictureRGB, 32) < 0)
    {
      CLog::LogF(LOGERROR, "Could not allocate temp buffer of size {} bytes", size);
      av_frame_free(&pictureRGB);
      return false;
    }
    needsCopy = true;
  }

  // Especially jpeg formats are full range this we need to take care here
  // Input Formats like RGBA are handled correctly automatically
  AVColorRange range = frame->color_range;
  AVPixelFormat pixFormat = ConvertFormats(frame);

  SwsContext* context = sws_getContext(frame->width, frame->height, pixFormat, width, height,
                                       outFormat, SWS_BICUBIC, NULL, NULL, NULL);

  int* inv_table = nullptr;
  int* table = nullptr;
  int srcRange, dstRange, brightness, contrast, saturation;
  sws_getColorspaceDetails(context, &inv_table, &srcRange, &table, &dstRange, &brightness,
                           &contrast, &saturation);
  if (range == AVCOL_RANGE_JPEG)
    srcRange = 1;
  // unspecified matrices get BT.601, swscale's default
  sws_setColorspaceDetails(context, sws_getCoefficients(frame->colorspace), srcRange, table,
                           dstRange, brightness, contrast, saturation);

  sws_scale(context, frame->data, frame->linesize, 0, frame->height, pictureRGB->data,
            pictureRGB->linesize);
  sws_freeContext(context);

#if defined(HAVE_LCMS2)
  m_colorMatrix.reset();
  if (m_colorMode == ImageColorMode::KEEP_GAMUT)
    m_colorMatrix = KeepGamut(frame, pictureRGB->data[0], width, height, pictureRGB->linesize[0]);
  if (m_colorMode != ImageColorMode::AS_IS && !m_colorMatrix)
    ConvertToSRGB(frame, pictureRGB->data[0], width, height, pictureRGB->linesize[0]);
#endif

  if (needsCopy)
  {
    int minPitch = std::min((int)pitch, pictureRGB->linesize[0]);
    if (minPitch < 0)
    {
      CLog::LogF(LOGERROR, "negative pitch or height");
      av_frame_free(&pictureRGB);
      return false;
    }
    const unsigned char *src = pictureRGB->data[0];
    unsigned char* dst = pixels;

    for (unsigned int y = 0; y < height; y++)
    {
      memcpy(dst, src, minPitch);
      src += pictureRGB->linesize[0];
      dst += pitch;
    }
    av_frame_free(&pictureRGB);
  }
  else
  {
    // we only lended the data so don't get it deleted
    pictureRGB->data[0] = nullptr;
    av_frame_free(&pictureRGB);
  }

  // update width and height
  m_height = height;
  m_width = width;

  return true;
}

void CFFmpegImage::SetColorMetadata(const ImageColorMetadata& color)
{
  m_color = color;
}

bool CFFmpegImage::CreateThumbnailFromSurface(unsigned char* bufferin, unsigned int width,
                                             unsigned int height, unsigned int format,
                                             unsigned int pitch,
                                             const std::string& destFile,
                                             unsigned char* &bufferout,
                                             unsigned int &bufferoutSize)
{
  // XB_FMT_A8R8G8B8 is BGRA byte order. The OPAQUE flag drops a source alpha via
  // an X-variant; the capture path also passes RGBA8 and packed X2BGR10.
  const bool opaque = (format & XB_FMT_OPAQUE) != 0;
  const unsigned int baseFormat = format & XB_FMT_MASK;
  if (baseFormat != XB_FMT_A8R8G8B8 && baseFormat != XB_FMT_RGBA8 && baseFormat != XB_FMT_RGBA16 &&
      baseFormat != XB_FMT_X2BGR10)
  {
    CLog::Log(LOGERROR, "Supplied format: {} is not supported.", format);
    return false;
  }

  bool is16bit = (baseFormat == XB_FMT_RGBA16 || baseFormat == XB_FMT_X2BGR10);

  // XB_FMT_OPAQUE 16-bit sources carry undefined alpha; RGB48 output drops it
  const AVPixelFormat fmt16bit = opaque ? AV_PIX_FMT_RGB48BE : AV_PIX_FMT_RGBA64BE;

  bool jpg_output = false;
  if (m_strMimeType == "image/jpeg" || m_strMimeType == "image/jpg")
    jpg_output = true;
  else if (m_strMimeType == "image/png")
    jpg_output = false;
  else
  {
    CLog::Log(LOGERROR, "Output Format is not supported: {} is not supported.", destFile);
    return false;
  }

  ThumbDataManagement tdm;

  tdm.codec = avcodec_find_encoder(jpg_output ? AV_CODEC_ID_MJPEG : AV_CODEC_ID_PNG);
  if (!tdm.codec)
  {
    CLog::Log(LOGERROR, "You are missing a working encoder for format: {}",
              jpg_output ? "JPEG" : "PNG");
    return false;
  }

  tdm.avOutctx = avcodec_alloc_context3(tdm.codec);
  if (!tdm.avOutctx)
  {
    CLog::Log(LOGERROR, "Could not allocate context for thumbnail: {}", destFile);
    return false;
  }

  tdm.avOutctx->height = height;
  tdm.avOutctx->width = width;
  tdm.avOutctx->time_base.num = 1;
  tdm.avOutctx->time_base.den = 1;
  tdm.avOutctx->pix_fmt = jpg_output ? AV_PIX_FMT_YUVJ420P : is16bit ? fmt16bit : AV_PIX_FMT_RGBA;
  tdm.avOutctx->flags = AV_CODEC_FLAG_QSCALE;
  tdm.avOutctx->mb_lmin = tdm.avOutctx->qmin * FF_QP2LAMBDA;
  tdm.avOutctx->mb_lmax = tdm.avOutctx->qmax * FF_QP2LAMBDA;
  unsigned int quality =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_imageQualityJpeg;
  tdm.avOutctx->global_quality =
      jpg_output ? quality * FF_QP2LAMBDA : tdm.avOutctx->qmin * FF_QP2LAMBDA;

  unsigned int internalBufOutSize = 0;

  int size = av_image_get_buffer_size(tdm.avOutctx->pix_fmt, tdm.avOutctx->width, tdm.avOutctx->height, 16);
  if (size < 0)
  {
    CLog::Log(LOGERROR, "Could not compute picture size for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }
  internalBufOutSize = (unsigned int) size;

  tdm.intermediateBuffer = (uint8_t*) av_malloc(internalBufOutSize);
  if (!tdm.intermediateBuffer)
  {
    CLog::Log(LOGERROR, "Could not allocate memory for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }

  if (avcodec_open2(tdm.avOutctx, tdm.codec, NULL) < 0)
  {
    CLog::Log(LOGERROR, "Could not open avcodec context thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }

  tdm.frame_input = av_frame_alloc();
  if (!tdm.frame_input)
  {
    CLog::Log(LOGERROR, "Could not allocate frame for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }

  // convert the RGB32 frame to AV_PIX_FMT_YUV420P - we use this later on as AV_PIX_FMT_YUVJ420P
  tdm.frame_temporary = av_frame_alloc();
  if (!tdm.frame_temporary)
  {
    CLog::Log(LOGERROR, "Could not allocate frame for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }

  AVPixelFormat intermediateFmt = jpg_output ? AV_PIX_FMT_YUV420P
                                  : is16bit  ? fmt16bit
                                             : AV_PIX_FMT_RGBA;
  if (av_image_fill_arrays(tdm.frame_temporary->data, tdm.frame_temporary->linesize,
                           tdm.intermediateBuffer, intermediateFmt, width, height, 16) < 0)
  {
    CLog::Log(LOGERROR, "Could not fill picture for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }

  uint8_t* src[] = { bufferin, NULL, NULL, NULL };
  int srcStride[] = { (int) pitch, 0, 0, 0};

  //input size == output size which means only pix_fmt conversion; opaque uses an
  //X-variant source so swscale drops the framebuffer alpha
  AVPixelFormat srcFmt;
  switch (baseFormat)
  {
    case XB_FMT_RGBA8:
      srcFmt = opaque ? AV_PIX_FMT_RGB0 : AV_PIX_FMT_RGBA;
      break;
    case XB_FMT_RGBA16:
      srcFmt = AV_PIX_FMT_RGBA64LE;
      break;
    case XB_FMT_X2BGR10:
      srcFmt = AV_PIX_FMT_X2BGR10LE;
      break;
    default: // XB_FMT_A8R8G8B8
      srcFmt = opaque ? AV_PIX_FMT_BGR0 : AV_PIX_FMT_RGB32;
      break;
  }
  AVPixelFormat dstFmt = jpg_output ? AV_PIX_FMT_YUV420P : is16bit ? fmt16bit : AV_PIX_FMT_RGBA;
  // SWS_ACCURATE_RND skips RGB->YUV fast paths that ignore the range set below
  tdm.sws = sws_getContext(width, height, srcFmt, width, height, dstFmt,
                           jpg_output ? SWS_ACCURATE_RND : 0, nullptr, nullptr, nullptr);
  if (!tdm.sws)
  {
    CLog::Log(LOGERROR, "Could not setup scaling context for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }

  // Setup jpeg range for sws
  if (jpg_output)
  {
    int* inv_table = nullptr;
    int* table = nullptr;
    int srcRange, dstRange, brightness, contrast, saturation;

    if (sws_getColorspaceDetails(tdm.sws, &inv_table, &srcRange, &table, &dstRange, &brightness, &contrast, &saturation) < 0)
    {
      CLog::Log(LOGERROR, "SWS_SCALE failed to get ColorSpaceDetails for thumbnail: {}", destFile);
      CleanupLocalOutputBuffer();
      return false;
    }
    dstRange = 1; // jpeg full range yuv420p output
    srcRange = 0; // full range RGB32 input
    if (sws_setColorspaceDetails(tdm.sws, inv_table, srcRange, table, dstRange, brightness, contrast, saturation) < 0)
    {
      CLog::Log(LOGERROR, "SWS_SCALE failed to set ColorSpace Details for thumbnail: {}", destFile);
      CleanupLocalOutputBuffer();
      return false;
    }
  }

  if (sws_scale(tdm.sws, src, srcStride, 0, height, tdm.frame_temporary->data, tdm.frame_temporary->linesize) < 0)
  {
    CLog::Log(LOGERROR, "SWS_SCALE failed for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    return false;
  }
  tdm.frame_input->pts = 1;
  tdm.frame_input->quality = tdm.avOutctx->global_quality;
  tdm.frame_input->data[0] = tdm.frame_temporary->data[0];
  tdm.frame_input->data[1] = tdm.frame_temporary->data[1];
  tdm.frame_input->data[2] = tdm.frame_temporary->data[2];
  tdm.frame_input->height = height;
  tdm.frame_input->width = width;
  tdm.frame_input->linesize[0] = tdm.frame_temporary->linesize[0];
  tdm.frame_input->linesize[1] = tdm.frame_temporary->linesize[1];
  tdm.frame_input->linesize[2] = tdm.frame_temporary->linesize[2];
  // this is deprecated but mjpeg is not yet transitioned
  tdm.frame_input->format = jpg_output ? AV_PIX_FMT_YUVJ420P : is16bit ? fmt16bit : AV_PIX_FMT_RGBA;

  // CICP color signaling (PNG cICP/sRGB chunk). Only the PNG (RGB) path uses
  // it; JPEG ignores it. A negative code leaves the field unset.
  if (!jpg_output)
  {
    if (m_color.primaries >= 0)
      tdm.frame_input->color_primaries = static_cast<AVColorPrimaries>(m_color.primaries);
    if (m_color.transfer >= 0)
      tdm.frame_input->color_trc = static_cast<AVColorTransferCharacteristic>(m_color.transfer);
    if (m_color.range >= 0)
      tdm.frame_input->color_range = static_cast<AVColorRange>(m_color.range);
  }

  int got_package = 0;
  AVPacket* avpkt;
  avpkt = av_packet_alloc();

  int ret = EncodeFFmpegFrame(tdm.avOutctx, avpkt, &got_package, tdm.frame_input);

  if ((ret < 0) || (got_package == 0))
  {
    CLog::Log(LOGERROR, "Could not encode thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    av_packet_free(&avpkt);
    return false;
  }

  bufferoutSize = avpkt->size;
  m_outputBuffer = (uint8_t*) av_malloc(bufferoutSize);
  if (!m_outputBuffer)
  {
    CLog::Log(LOGERROR, "Could not generate allocate memory for thumbnail: {}", destFile);
    CleanupLocalOutputBuffer();
    av_packet_free(&avpkt);
    return false;
  }
  // update buffer ptr for caller
  bufferout = m_outputBuffer;

  // copy avpkt data into outputbuffer
  memcpy(m_outputBuffer, avpkt->data, avpkt->size);
  av_packet_free(&avpkt);

  return true;
}

void CFFmpegImage::ReleaseThumbnailBuffer()
{
  CleanupLocalOutputBuffer();
}

void CFFmpegImage::CleanupLocalOutputBuffer()
{
  av_free(m_outputBuffer);
  m_outputBuffer = nullptr;
}

std::shared_ptr<Frame> CFFmpegImage::ReadFrame()
{
  AVFrame* avframe = ExtractFrame();
  if (avframe == nullptr)
    return nullptr;
  std::shared_ptr<Frame> frame(new Frame());

#if LIBAVCODEC_VERSION_MAJOR < 60
  frame->m_delay = (unsigned int)avframe->pkt_duration;
#else
  frame->m_delay = (unsigned int)avframe->duration;
#endif

  frame->m_pitch = avframe->width * 4;
  frame->m_pImage = (unsigned char*) av_malloc(avframe->height * frame->m_pitch);
  DecodeFrame(avframe, avframe->width, avframe->height, frame->m_pitch, frame->m_pImage);
  av_frame_free(&avframe);
  return frame;
}
