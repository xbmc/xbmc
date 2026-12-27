/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererVideoProcessorGLES.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/DVDCodecs/Video/AddonVideoProcessor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecProcessor.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/EGLFence.h"
#include "utils/GLUtils.h"
#include "windowing/WinSystem.h"
#include "windowing/linux/WinSystemEGL.h"

#include <algorithm>
#include <limits>
#include <utility>

#include <drm_fourcc.h>

using namespace KODI::UTILS::EGL;

namespace
{
void BindFiltered(GLuint texture, GLint filter)
{
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
} // namespace

void CRendererVideoProcessorGLES::Register()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR)->SetVisible(true);
  CDVDVideoCodecProcessor::Register(Describe);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer(
      "addon_processor",
      [](CVideoBuffer* buffer) -> CBaseRenderer*
      {
        return dynamic_cast<CVideoBufferProcessed*>(buffer) ? new CRendererVideoProcessorGLES()
                                                            : nullptr;
      });
}

bool CRendererVideoProcessorGLES::Describe(const VideoPicture& picture,
                                           VIDEO_PROCESSOR_STREAM& stream,
                                           std::shared_ptr<void>& /*device*/)
{
  stream.graphics = VIDEO_PROCESSOR_GRAPHICS_GLES;
  stream.display.hdr = CServiceBroker::GetWinSystem()->IsHDRDisplaySettingEnabled();

  auto* drm = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (!drm)
    return CDVDVideoCodecProcessor::DescribePlanar(picture, stream);

  const auto* winSystem =
      dynamic_cast<KODI::WINDOWING::LINUX::CWinSystemEGL*>(CServiceBroker::GetWinSystem());
  if (!winSystem || !drm->AcquireDescriptor())
    return false;

  const uint32_t fourcc = drm->IsValid() ? drm->GetDescriptor()->layers[0].format : 0;
  const bool supported =
      (fourcc == DRM_FORMAT_YUV420 || fourcc == DRM_FORMAT_NV12 || fourcc == DRM_FORMAT_P010) &&
      CDRMPRIMETextureYUV::CanImport(winSystem->GetEGLDisplay(), *drm);
  drm->ReleaseDescriptor();

  stream.layout = fourcc == DRM_FORMAT_YUV420 ? VIDEO_PROCESSOR_LAYOUT_PLANAR
                                              : VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR;
  stream.bit_depth = fourcc == DRM_FORMAT_P010 ? 10 : 8;
  return supported;
}

CRendererVideoProcessorGLES::CRendererVideoProcessorGLES() = default;

CRendererVideoProcessorGLES::~CRendererVideoProcessorGLES()
{
  glFinish(); // before the decoder gets its buffers back
  for (int i = 0; i < NUM_BUFFERS; ++i)
    DeleteTexture(i);

  // renderer destruction runs on the render thread with the GL context current
  if (m_processor)
    m_processor->ReleaseGraphics();
  m_texturePool.ReleaseAll();
  for (const Upload& upload : m_uploads)
    glDeleteTextures(3, upload.planes);
}

bool CRendererVideoProcessorGLES::Configure(const VideoPicture& picture,
                                            float fps,
                                            unsigned int orientation)
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(picture.videoBuffer);
  const auto* winSystem =
      dynamic_cast<KODI::WINDOWING::LINUX::CWinSystemEGL*>(CServiceBroker::GetWinSystem());
  if (!buffer || !winSystem)
    return false;

  m_processor = buffer->processor;
  const VIDEO_PROCESSOR_STREAM& stream = m_processor->GetStream();
  m_planar = stream.layout == VIDEO_PROCESSOR_LAYOUT_PLANAR;
  m_textureBits = m_planar ? static_cast<int>(stream.bit_depth) : 8;

  m_texturePool.Init(winSystem->GetEGLDisplay());
  for (auto& fence : m_fences)
    fence = std::make_unique<CEGLFence>(winSystem->GetEGLDisplay());

  // For each eye its own view of a 3D picture
  m_iFlags = GetFlagsStereoMode(picture.stereoMode);
  return CLinuxRendererGLES::Configure(picture, fps, orientation);
}

bool CRendererVideoProcessorGLES::ConfigChanged(const VideoPicture& picture)
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(picture.videoBuffer);
  return !buffer || buffer->processor != m_processor;
}

EShaderFormat CRendererVideoProcessorGLES::GetShaderFormat()
{
  // SHADER_YV12_10 only selects sampling of the red channel, UploadTexture() sets the depth
  return m_planar ? SHADER_YV12_10 : SHADER_NV12_RRG;
}

bool CRendererVideoProcessorGLES::CreateTexture(int index)
{
  DeleteTexture(index);

  YuvImage& image = m_buffers[index].image;
  image = {};
  image.width = m_sourceWidth;
  image.height = m_sourceHeight;
  image.cshift_x = image.cshift_y = 1;

  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    CYuvPlane& plane = m_buffers[index].fields[FIELD_FULL][i];
    plane = {};
    plane.texwidth = m_sourceWidth >> (i ? 1 : 0);
    plane.texheight = m_sourceHeight >> (i ? 1 : 0);
    plane.pixpertex_x = plane.pixpertex_y = 1;
  }
  // RenderUpdate() skips a buffer without a texture, UploadTexture() sets the real one
  m_buffers[index].fields[FIELD_FULL][0].id = std::numeric_limits<GLuint>::max();
  return true;
}

void CRendererVideoProcessorGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);
  for (CYuvPlane& plane : m_buffers[index].fields[FIELD_FULL])
    plane.id = 0;
}

bool CRendererVideoProcessorGLES::UploadTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(buf.videoBuffer);
  if (!buffer)
    return false;

  CalculateTextureSourceRects(index, YuvImage::MAX_PLANES);

  // Shown again, for the other eye or while paused
  if (buf.loaded && m_renderedIndex == index)
    return true;

  VIDEO_PROCESSOR_TEXTURES current = {};
  VIDEO_PROCESSOR_TEXTURES next = {};
  if (!GetTextures(*buffer->current, current))
    return false;
  const bool complete = !buffer->next || GetTextures(*buffer->next, next);

  VIDEO_PROCESSOR_TEXTURES output = current;
  m_rendered[index] = true; // the GPU can read the source even when nothing is drawn
  const bool rendered = complete && m_processor->Render(current, buffer->next ? &next : nullptr,
                                                        buffer->position, output);
  VerifyGLState();
  // The display stays in the mode of the output, and no shader converts the source to it
  if (!rendered && (!buffer->HasSourceLayout() ||
                    (m_passthroughHDR &&
                     buffer->output.color_transfer != buffer->current->picture.color_transfer)))
    return false;

  if (!m_planar)
    output.planes[2] = output.planes[1];
  SetBufferColor(buf, rendered ? buffer->output : buffer->current->picture);

  const GLint filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    buf.fields[FIELD_FULL][i].id = static_cast<GLuint>(output.planes[i]);
    BindFiltered(buf.fields[FIELD_FULL][i].id, filter);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();

  buf.m_srcTextureBits = rendered ? 8 : m_textureBits;
  buf.loaded = true;
  m_renderedIndex = index;
  return true;
}

bool CRendererVideoProcessorGLES::GetTextures(const VideoProcessorSource& source,
                                              VIDEO_PROCESSOR_TEXTURES& textures)
{
  textures.id = source.id;
  textures.pts = source.picture.pts;
  textures.max_cll = source.GetMaxCll();
  textures.max_fall = source.GetMaxFall();
  textures.scale = m_textureBits > 8 ? 65535.0f / static_cast<float>((1 << m_textureBits) - 1) : 1;

  if (auto* drm = dynamic_cast<CVideoBufferDRMPRIME*>(source.picture.videoBuffer))
  {
    const CDRMPRIMETextureYUV* texture = m_texturePool.GetYUV(drm);
    if (!texture)
      return false;
    for (int i = 0; i < texture->GetNumPlanes(); ++i)
      textures.planes[i] = texture->GetTexture(i);
  }
  else
  {
    // Replace the older one of the two
    auto upload = std::ranges::find(m_uploads, source.id, &Upload::id);
    if (upload == m_uploads.end())
    {
      upload = std::ranges::min_element(m_uploads, {}, &Upload::id);
      if (!UploadSource(source, *upload))
        return false;
    }
    std::ranges::copy(upload->planes, textures.planes);
  }

  // They have the filter of the scaling method when they were shown unprocessed
  for (const uintptr_t plane : textures.planes)
  {
    if (plane)
      BindFiltered(static_cast<GLuint>(plane), GL_LINEAR);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  return true;
}

bool CRendererVideoProcessorGLES::UploadSource(const VideoProcessorSource& source, Upload& upload)
{
  uint8_t* data[YuvImage::MAX_PLANES] = {};
  int strides[YuvImage::MAX_PLANES] = {};
  source.picture.videoBuffer->GetPlanes(data);
  source.picture.videoBuffer->GetStrides(strides);

#if defined(GL_R16_EXT)
  const GLint internalFormat = m_textureBits > 8 ? GL_R16_EXT : GL_LUMINANCE;
#else
  const GLint internalFormat = GL_LUMINANCE;
#endif
  const GLenum format = m_textureBits > 8 ? GL_RED : GL_LUMINANCE;
  const GLenum type = m_textureBits > 8 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    if (!data[i])
      return false;

    CYuvPlane plane;
    plane.texwidth = i ? (source.picture.iWidth + 1) / 2 : source.picture.iWidth;
    plane.texheight = i ? (source.picture.iHeight + 1) / 2 : source.picture.iHeight;
    if (!upload.planes[i])
    {
      glGenTextures(1, &upload.planes[i]);
      BindFiltered(upload.planes[i], GL_LINEAR);
      glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, plane.texwidth, plane.texheight, 0, format,
                   type, nullptr);
    }
    plane.id = upload.planes[i];
    LoadPlane(plane, format, plane.texwidth, plane.texheight, strides[i], m_textureBits > 8 ? 2 : 1,
              data[i]);
  }
  VerifyGLState();

  upload.id = source.id;
  return true;
}

void CRendererVideoProcessorGLES::AfterRenderHook(int index)
{
  // No fence before the frame is complete: it can make the driver draw what there is so far, without
  // the GUI and maybe into a buffer that is still on the display
  m_rendered[index] = true;
}

bool CRendererVideoProcessorGLES::NeedBuffer(int index)
{
  // Called between two frames
  if (std::exchange(m_rendered[index], false))
  {
    m_fences[index]->DestroyFence();
    m_fences[index]->CreateFence();
    glFlush(); // it has to be signaled without a next frame
  }
  return m_fences[index] && !m_fences[index]->IsSignaled();
}

void CRendererVideoProcessorGLES::ReleaseBuffer(int index)
{
  // Called for a buffer that is still needed when the GUI is not rendered
  if (m_rendered[index] || (m_fences[index] && !m_fences[index]->IsSignaled()))
    glFinish();
  m_rendered[index] = false;
  if (m_fences[index])
    m_fences[index]->DestroyFence();
  CLinuxRendererGLES::ReleaseBuffer(index);
}
