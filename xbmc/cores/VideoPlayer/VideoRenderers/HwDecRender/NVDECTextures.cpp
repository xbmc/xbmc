/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NVDECTextures.h"

#include "utils/GLUtils.h"
#include "utils/log.h"

using namespace NVDEC;

namespace
{
#if defined(HAS_GLES)
// GLES 3 core and GL_EXT_texture_norm16, same values as in desktop GL.
constexpr GLint FORMAT_R8 = GL_R8_EXT;
constexpr GLint FORMAT_RG8 = GL_RG8_EXT;
constexpr GLint FORMAT_R16 = GL_R16_EXT;
constexpr GLint FORMAT_RG16 = GL_RG16_EXT;
constexpr GLenum FORMAT_RED = GL_RED_EXT;
constexpr GLenum FORMAT_RG = GL_RG_EXT;
#else
constexpr GLint FORMAT_R8 = GL_R8;
constexpr GLint FORMAT_RG8 = GL_RG8;
constexpr GLint FORMAT_R16 = GL_R16;
constexpr GLint FORMAT_RG16 = GL_RG16;
constexpr GLenum FORMAT_RED = GL_RED;
constexpr GLenum FORMAT_RG = GL_RG;
#endif

bool CheckCU(CUresult result, const char* call)
{
  if (result == CUDA_SUCCESS)
    return true;

  const char* name = nullptr;
  GetCudaFunctions()->cuGetErrorName(result, &name);
  CLog::Log(LOGERROR, "NVDEC GL interop: {} failed: {}", call, name ? name : "unknown error");
  return false;
}

//! Makes a CUDA context current on this thread for the lifetime of the scope.
class CCudaContextScope
{
public:
  explicit CCudaContextScope(CUcontext context)
  {
    m_ok = CheckCU(GetCudaFunctions()->cuCtxPushCurrent(context), "cuCtxPushCurrent");
  }
  ~CCudaContextScope()
  {
    if (m_ok)
    {
      CUcontext dummy;
      GetCudaFunctions()->cuCtxPopCurrent(&dummy);
    }
  }
  CCudaContextScope(const CCudaContextScope&) = delete;
  CCudaContextScope& operator=(const CCudaContextScope&) = delete;

  bool Ok() const { return m_ok; }

private:
  bool m_ok = false;
};
} // namespace

bool CNVDECTextures::Upload(const CVideoBufferNVDEC& buffer, GLint filter)
{
  const AVFrame* frame = buffer.GetFrame();

  if (m_format != buffer.GetSwFormat() || m_width != frame->width || m_height != frame->height ||
      m_context != buffer.GetCudaContext())
  {
    Release();
    if (!Setup(buffer, filter))
    {
      Release();
      return false;
    }
  }

  return Copy(buffer);
}

bool CNVDECTextures::Setup(const CVideoBufferNVDEC& buffer, GLint filter)
{
  const AVFrame* frame = buffer.GetFrame();
  const bool deep = buffer.GetSwFormat() != AV_PIX_FMT_NV12;

  const GLint internalFormat[2] = {deep ? FORMAT_R16 : FORMAT_R8, deep ? FORMAT_RG16 : FORMAT_RG8};
  const GLenum pixelFormat[2] = {FORMAT_RED, FORMAT_RG};
  const GLenum pixelType = deep ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
  const int width[2] = {frame->width, (frame->width + 1) / 2};
  const int height[2] = {frame->height, (frame->height + 1) / 2};

  glGenTextures(2, m_id.data());
  for (int p = 0; p < 2; ++p)
  {
    glBindTexture(GL_TEXTURE_2D, m_id[p]);
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat[p], width[p], height[p], 0, pixelFormat[p],
                 pixelType, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();

  m_context = buffer.GetCudaContext();
  m_device = av_buffer_ref(buffer.GetDeviceRef());
  if (!m_device)
    return false;

  CCudaContextScope scope(m_context);
  if (!scope.Ok())
    return false;

  // Fails as well when the texture format isn't supported and has no storage.
  for (int p = 0; p < 2; ++p)
  {
    if (!CheckCU(
            GetCudaFunctions()->cuGraphicsGLRegisterImage(&m_resource[p], m_id[p], GL_TEXTURE_2D,
                                                          CU_GRAPHICS_REGISTER_FLAGS_WRITE_DISCARD),
            "cuGraphicsGLRegisterImage"))
      return false;
  }

  m_width = frame->width;
  m_height = frame->height;
  m_format = buffer.GetSwFormat();
  return true;
}

bool CNVDECTextures::Copy(const CVideoBufferNVDEC& buffer)
{
  const AVFrame* frame = buffer.GetFrame();
  CudaFunctions* cu = GetCudaFunctions();

  CCudaContextScope scope(m_context);
  if (!scope.Ok() ||
      !CheckCU(cu->cuGraphicsMapResources(2, m_resource.data(), nullptr), "cuGraphicsMapResources"))
    return false;

  bool ok = true;
  const int bytesPerSample = m_format == AV_PIX_FMT_NV12 ? 1 : 2;
  for (int p = 0; p < 2 && ok; ++p)
  {
    CUarray array = nullptr;
    ok = CheckCU(cu->cuGraphicsSubResourceGetMappedArray(&array, m_resource[p], 0, 0),
                 "cuGraphicsSubResourceGetMappedArray");
    if (!ok)
      break;

    // The chroma plane holds width/2 interleaved U/V pairs, i.e. width samples per row.
    CUDA_MEMCPY2D copy{};
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.srcDevice = reinterpret_cast<CUdeviceptr>(frame->data[p]);
    copy.srcPitch = static_cast<size_t>(frame->linesize[p]);
    copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
    copy.dstArray = array;
    copy.WidthInBytes =
        static_cast<size_t>(p == 0 ? frame->width : ((frame->width + 1) / 2) * 2) * bytesPerSample;
    copy.Height = static_cast<size_t>(p == 0 ? frame->height : (frame->height + 1) / 2);
    ok = CheckCU(cu->cuMemcpy2D(&copy), "cuMemcpy2D");
  }

  // GL must not sample the textures while they are still mapped.
  return CheckCU(cu->cuGraphicsUnmapResources(2, m_resource.data(), nullptr),
                 "cuGraphicsUnmapResources") &&
         ok;
}

void CNVDECTextures::Release()
{
  if (m_context && (m_resource[0] || m_resource[1]))
  {
    CCudaContextScope scope(m_context);
    for (const auto& resource : m_resource)
    {
      if (resource && scope.Ok())
        GetCudaFunctions()->cuGraphicsUnregisterResource(resource);
    }
  }
  m_resource = {};

  if (m_id[0] || m_id[1])
    glDeleteTextures(2, m_id.data());
  m_id = {};

  av_buffer_unref(&m_device);
  m_context = nullptr;
  m_width = 0;
  m_height = 0;
  m_format = AV_PIX_FMT_NONE;
}
