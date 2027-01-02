/*
 *      Initial code sponsored by: Voddler Inc (voddler.com)
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OverlayRendererGLES.h"

#include "LinuxRendererGLES.h"
#include "OverlayRenderer.h"
#include "OverlayRendererUtil.h"
#include "RenderManager.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayImage.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySSA.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "rendering/GLExtensions.h"
#include "rendering/MatrixGL.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "utils/GLUtils.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <cmath>
#include <utility>

// GLES2.0 cant do CLAMP, but can do CLAMP_TO_EDGE.
#define GL_CLAMP GL_CLAMP_TO_EDGE

#define USE_PREMULTIPLIED_ALPHA 1

using namespace OVERLAY;

static void LoadTexture(GLenum target,
                        GLsizei width,
                        GLsizei height,
                        GLsizei stride,
                        GLfloat* u,
                        GLfloat* v,
                        bool alpha,
                        const GLvoid* pixels)
{
  int width2 = width;
  int height2 = height;
  char* pixelVector = NULL;
  const GLvoid* pixelData = pixels;

  GLenum internalFormat = alpha ? GL_ALPHA : GL_RGBA;
  GLenum externalFormat = alpha ? GL_ALPHA : GL_RGBA;

  int bytesPerPixel = KODI::UTILS::GL::glFormatElementByteCount(externalFormat);

  bool bgraSupported = false;

  if (!alpha)
  {
    if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_format_BGRA8888) ||
        CGLExtensions::IsExtensionSupported(CGLExtensions::IMG_texture_format_BGRA8888))
    {
      bgraSupported = true;
      internalFormat = externalFormat = GL_BGRA_EXT;
    }
    else if (CGLExtensions::IsExtensionSupported(CGLExtensions::APPLE_texture_format_BGRA8888))
    {
      // Apple's implementation does not conform to spec. Instead, they require
      // differing format/internalformat, more like GL.
      bgraSupported = true;
      externalFormat = GL_BGRA_EXT;
    }
  }

  int bytesPerLine = bytesPerPixel * width;

  if (!alpha && !bgraSupported)
  {
    pixelVector = (char*)malloc(bytesPerLine * height);

    const char* src = (const char*)pixels;
    char* dst = pixelVector;
    for (int y = 0; y < height; ++y)
    {
      src = (const char*)pixels + y * stride;
      dst = pixelVector + y * bytesPerLine;

      for (GLsizei i = 0; i < width; i++, src += 4, dst += 4)
      {
        dst[0] = src[2];
        dst[1] = src[1];
        dst[2] = src[0];
        dst[3] = src[3];
      }
    }

    pixelData = pixelVector;
    stride = 4 * width;
  }
  /** OpenGL ES does not support strided texture input. Make a copy without stride **/
  else if (stride != bytesPerLine)
  {
    pixelVector = (char*)malloc(bytesPerLine * height);

    const char* src = (const char*)pixels;
    char* dst = pixelVector;
    for (int y = 0; y < height; ++y)
    {
      memcpy(dst, src, bytesPerLine);
      src += stride;
      dst += bytesPerLine;
    }

    pixelData = pixelVector;
    stride = bytesPerLine;
  }

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  glTexImage2D(target, 0, internalFormat, width2, height2, 0, externalFormat, GL_UNSIGNED_BYTE,
               NULL);
  VerifyGLState();

  glTexSubImage2D(target, 0, 0, 0, width, height, externalFormat, GL_UNSIGNED_BYTE, pixelData);
  VerifyGLState();

  if (height < height2)
    glTexSubImage2D(target, 0, 0, height, width, 1, externalFormat, GL_UNSIGNED_BYTE,
                    (const unsigned char*)pixelData + stride * (height - 1));

  if (width < width2)
    glTexSubImage2D(target, 0, width, 0, 1, height, externalFormat, GL_UNSIGNED_BYTE,
                    (const unsigned char*)pixelData + bytesPerPixel * (width - 1));

  free(pixelVector);

  *u = (GLfloat)width / width2;
  *v = (GLfloat)height / height2;
}

std::shared_ptr<COverlay> COverlay::Create(const CDVDOverlayImage& o, CRect& rSource)
{
  return std::make_shared<COverlayTextureGLES>(o, rSource);
}

COverlayTextureGLES::COverlayTextureGLES(const CDVDOverlayImage& o, CRect& rSource)
{
  m_isHDROverlay = o.m_isHDROverlay;

  glGenTextures(1, &m_texture);
  glBindTexture(GL_TEXTURE_2D, m_texture);

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

  if (o.palette.empty())
  {
    m_pma = false;
    const uint32_t* rgba = reinterpret_cast<const uint32_t*>(o.pixels.data());
    LoadTexture(GL_TEXTURE_2D, o.width, o.height, o.linesize, &m_u, &m_v, false, rgba);
  }
  else
  {
    m_pma = !!USE_PREMULTIPLIED_ALPHA;
    std::vector<uint32_t> convertedPalette;
    const std::vector<uint32_t>* paletteOverride = nullptr;

    // the direct back-buffer draw in Render bypasses the composite's
    // limited-range encode, so apply it to the palette here
    //! @todo Move this into the overlay shader once limited-range and
    //! full-range GUI shader variants are kept compiled in parallel and
    //! selectable per draw; then this draw selects the limited variant.
    const bool limitedRange = m_isHDROverlay && CServiceBroker::GetWinSystem()->IsHdrComposite() &&
                              CServiceBroker::GetWinSystem()->UseLimitedColor();
    if (limitedRange)
    {
      convertedPalette = o.palette;
      for (uint32_t& entry : convertedPalette)
      {
        const uint32_t alpha = (entry >> PIXEL_ASHIFT) & 0xff;
        const auto encode = [this, entry, alpha](int shift)
        {
          const uint32_t channel = (entry >> shift) & 0xff;
          const uint32_t value = m_pma ? channel * alpha / 255 : channel;
          return ((value * 219 + alpha * 16 + 127) / 255) << shift;
        };
        entry = (alpha << PIXEL_ASHIFT) | encode(PIXEL_RSHIFT) | encode(PIXEL_GSHIFT) |
                encode(PIXEL_BSHIFT);
      }
      paletteOverride = &convertedPalette;
    }
    else if (OVERLAY::ShouldConvertPQPaletteToSRGB(o.m_isHDROverlay))
    {
      convertedPalette = o.palette;
      OVERLAY::ConvertPQPaletteToSRGB(convertedPalette);
      paletteOverride = &convertedPalette;
    }

    std::vector<uint32_t> rgba(static_cast<size_t>(o.width) * o.height);
    convert_rgba(o, m_pma && !limitedRange, rgba, paletteOverride);
    LoadTexture(GL_TEXTURE_2D, o.width, o.height, o.width * 4, &m_u, &m_v, false, rgba.data());
  }

  glBindTexture(GL_TEXTURE_2D, 0);

  if (o.source_width > 0 && o.source_height > 0)
  {
    m_pos = POSITION_RELATIVE;
    m_x = (0.5f * o.width + o.x) / o.source_width;
    m_y = (0.5f * o.height + o.y) / o.source_height;

    const float subRatio{static_cast<float>(o.source_width) / o.source_height};
    const float vidRatio{rSource.Width() / rSource.Height()};

    // We always consider aligning 4/3 subtitles to the video,
    // for example SD DVB subtitles (4/3) must be stretched on fullhd video

    if (std::fabs(subRatio - vidRatio) < 0.001f || IsSquareResolution(subRatio))
    {
      m_align = ALIGN_VIDEO;
      m_width = static_cast<float>(o.width) / o.source_width;
      m_height = static_cast<float>(o.height) / o.source_height;
    }
    else
    {
      // We should have a re-encoded/cropped (removed black bars) video source.
      // Then we cannot align to video otherwise the subtitles will be deformed
      // better align to screen by keeping the aspect-ratio.
      m_align = ALIGN_SCREEN_AR;
      m_width = static_cast<float>(o.width);
      m_height = static_cast<float>(o.height);
      m_source_width = static_cast<float>(o.source_width);
      m_source_height = static_cast<float>(o.source_height);
    }
  }
  else
  {
    m_align = ALIGN_VIDEO;
    m_pos = POSITION_ABSOLUTE;
    m_x = static_cast<float>(o.x);
    m_y = static_cast<float>(o.y);
    m_width = static_cast<float>(o.width);
    m_height = static_cast<float>(o.height);
  }
}

std::shared_ptr<COverlay> COverlay::Create(const CDVDOverlaySpu& o)
{
  return std::make_shared<COverlayTextureGLES>(o);
}

COverlayTextureGLES::COverlayTextureGLES(const CDVDOverlaySpu& o)
{
  int min_x, max_x, min_y, max_y;
  std::vector<uint32_t> rgba(static_cast<size_t>(o.width) * o.height);

  convert_rgba(o, USE_PREMULTIPLIED_ALPHA, min_x, max_x, min_y, max_y, rgba);

  glGenTextures(1, &m_texture);
  glBindTexture(GL_TEXTURE_2D, m_texture);

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

  LoadTexture(GL_TEXTURE_2D, max_x - min_x, max_y - min_y, o.width * 4, &m_u, &m_v, false,
              rgba.data() + min_x + min_y * o.width);

  glBindTexture(GL_TEXTURE_2D, 0);

  m_align = ALIGN_VIDEO;
  m_pos = POSITION_ABSOLUTE;
  m_x = static_cast<float>(min_x + o.x);
  m_y = static_cast<float>(min_y + o.y);
  m_width = static_cast<float>(max_x - min_x);
  m_height = static_cast<float>(max_y - min_y);
  m_pma = !!USE_PREMULTIPLIED_ALPHA;
}

std::shared_ptr<COverlay> COverlay::Create(ASS_Image* images, float width, float height)
{
  return std::make_shared<COverlayGlyphGLES>(images, width, height);
}

std::shared_ptr<COverlay> COverlay::Create(std::vector<SQuads>&& pages,
                                           float width,
                                           float height,
                                           COverlay* reuse)
{
  return std::make_shared<COverlayGlyphGLES>(std::move(pages), width, height,
                                             dynamic_cast<COverlayGlyphGLES*>(reuse));
}

COverlayGlyphGLES::COverlayGlyphGLES(ASS_Image* images, float width, float height)
{
  const int maxTextureSize =
      static_cast<int>(CServiceBroker::GetRenderSystem()->GetMaxTextureSize());
  std::vector<SQuads> pages;
  if (!convert_quad_pages(images, pages, maxTextureSize))
    pages.clear();
  Init(pages, width, height, nullptr);
}

COverlayGlyphGLES::COverlayGlyphGLES(std::vector<SQuads>&& pages,
                                     float width,
                                     float height,
                                     COverlayGlyphGLES* reuse)
{
  std::vector<Page> none;
  Init(pages, width, height, reuse ? &reuse->m_pages : &none);
}

void COverlayGlyphGLES::Init(std::vector<SQuads>& pages,
                             float width,
                             float height,
                             std::vector<Page>* reuse)
{
  m_width = 1.0;
  m_height = 1.0;
  m_align = ALIGN_SCREEN;
  m_pos = POSITION_RELATIVE;
  m_x = 0.0f;
  m_y = 0.0f;

  m_pages = std::vector<Page>(pages.size());
  for (size_t i = 0; i < pages.size(); ++i)
  {
    SQuads& quads = pages[i];
    Page& page = m_pages[i];
    float u;
    float v;

    // The texture's parameters are only set when it is created
    const auto createTexture = [&page]
    {
      glGenTextures(1, &page.texture);
      glBindTexture(GL_TEXTURE_2D, page.texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    };

    if (!reuse)
    {
      createTexture();
      LoadTexture(GL_TEXTURE_2D, quads.size_x, quads.size_y, quads.size_x, &u, &v, true,
                  quads.texture.data());
    }
    else
    {
      // Page sizes change with every text update, so storage is rounded up and taken over from the
      // previous overlay while it fits. Stale texels outside the page aren't sampled because the
      // packing leaves an empty gutter at its right and bottom edges.
      if (i < reuse->size() && (*reuse)[i].width >= quads.size_x &&
          (*reuse)[i].height >= quads.size_y)
      {
        std::swap(page.texture, (*reuse)[i].texture);
        page.width = (*reuse)[i].width;
        page.height = (*reuse)[i].height;
        glBindTexture(GL_TEXTURE_2D, page.texture);
      }
      else
      {
        constexpr GLsizei STEP = 64;
        page.width = (quads.size_x + STEP - 1) / STEP * STEP;
        page.height = (quads.size_y + STEP - 1) / STEP * STEP;
        createTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, page.width, page.height, 0, GL_ALPHA,
                     GL_UNSIGNED_BYTE, nullptr);
      }
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, quads.size_x, quads.size_y, GL_ALPHA,
                      GL_UNSIGNED_BYTE, quads.texture.data());
      VerifyGLState();
      u = static_cast<float>(quads.size_x) / page.width;
      v = static_cast<float>(quads.size_y) / page.height;
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    float scale_u = u / quads.size_x;
    float scale_v = v / quads.size_y;

    float scale_x = 1.0f / width;
    float scale_y = 1.0f / height;

    // Expand quads to triangles and upload once: glyph vertices never change after construction.
    // gles_shader_simple.vert reads texture coordinates as texel units offset by half a texel and
    // scales them by m_cordStep: cord = (attr - 0.5) * cordStep. Render() sets cordStep to 1, so
    // bias the normalised coordinates here to come back out unchanged.
    std::vector<VERTEX> vecVertices(6 * quads.quad.size());
    VERTEX* vertices = vecVertices.data();
    for (const SQuad& quad : quads.quad)
    {
      const auto vertex = [&](int offsetX, int offsetY)
      {
        const float texU = scale_u * (quad.u + offsetX);
        const float texV = scale_v * (quad.v + offsetY);
        const float posX = scale_x * (quad.x + offsetX);
        const float posY = scale_y * (quad.y + offsetY);
        return VERTEX{texU + 0.5f, texV + 0.5f, quad.r, quad.g, quad.b, quad.a, posX, posY, 0.0f};
      };
      vertices[0] = vertex(0, 0);
      vertices[1] = vertex(0, quad.h);
      vertices[2] = vertex(quad.w, 0);
      vertices[3] = vertices[1];
      vertices[4] = vertex(quad.w, quad.h);
      vertices[5] = vertices[2];
      vertices += 6;
    }

    page.vbo.SetData(vecVertices.data(), vecVertices.size(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    page.vertexCount = static_cast<GLsizei>(vecVertices.size());
  }
}

COverlayGlyphGLES::~COverlayGlyphGLES()
{
  for (const Page& page : m_pages)
    glDeleteTextures(1, &page.texture);
}

void COverlayGlyphGLES::Render(SRenderState& state)
{
  if (m_pages.empty())
    return;

  glEnable(GL_BLEND);

  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  glMatrixModview.Push();
  glMatrixModview->Translatef(state.x, state.y, 0.0f);
  glMatrixModview->Scalef(state.width, state.height, 1.0f);
  glMatrixModview.Load();

  CRenderSystemGLES* renderSystem =
      dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());

  renderSystem->EnableGUIShader(ShaderMethodGLES::SM_FONTS);
  glUniform4f(renderSystem->GUIShaderGetUniCol(), 1.0f, 1.0f, 1.0f, 1.0f);
  GLint posLoc = renderSystem->GUIShaderGetPos();
  GLint colLoc = renderSystem->GUIShaderGetCol();
  GLint tex0Loc = renderSystem->GUIShaderGetCoord0();
  GLint depthLoc = renderSystem->GUIShaderGetDepth();
  GLint matrixUniformLoc = renderSystem->GUIShaderGetMatrix();

  glUniform4f(renderSystem->GUIShaderGetCoordStep(), 1.0f, 1.0f, 1.0f, 1.0f);

  CMatrixGL matrix = glMatrixProject.Get();
  matrix.MultMatrixf(glMatrixModview.Get());
  glUniformMatrix4fv(matrixUniformLoc, 1, GL_FALSE, matrix);

  for (const Page& page : m_pages)
  {
    glBindTexture(GL_TEXTURE_2D, page.texture);
    page.vbo.Bind();

    glVertexAttribPointer(posLoc, 3, GL_FLOAT, GL_FALSE, sizeof(VERTEX),
                          reinterpret_cast<GLvoid*>(offsetof(VERTEX, x)));
    glVertexAttribPointer(colLoc, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(VERTEX),
                          reinterpret_cast<GLvoid*>(offsetof(VERTEX, r)));
    glVertexAttribPointer(tex0Loc, 2, GL_FLOAT, GL_FALSE, sizeof(VERTEX),
                          reinterpret_cast<GLvoid*>(offsetof(VERTEX, u)));

    glEnableVertexAttribArray(posLoc);
    glEnableVertexAttribArray(colLoc);
    glEnableVertexAttribArray(tex0Loc);

    glUniform1f(depthLoc, -1.0f);

    glDrawArrays(GL_TRIANGLES, 0, page.vertexCount);
    CRenderSystemBase::m_GUIElementCount++;

    glDisableVertexAttribArray(posLoc);
    glDisableVertexAttribArray(colLoc);
    glDisableVertexAttribArray(tex0Loc);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
  }

  renderSystem->DisableGUIShader();

  glMatrixModview.PopLoad();

  glDisable(GL_BLEND);

  glBindTexture(GL_TEXTURE_2D, 0);
}

COverlayTextureGLES::~COverlayTextureGLES()
{
  glDeleteTextures(1, &m_texture);
}

void COverlayTextureGLES::Render(SRenderState& state)
{
  glEnable(GL_BLEND);

  glBindTexture(GL_TEXTURE_2D, m_texture);
  if (m_pma)
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  else
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  CRect rd;
  if (m_pos == POSITION_RELATIVE)
  {
    float top = state.y - state.height * 0.5f;
    float bottom = state.y + state.height * 0.5f;
    float left = state.x - state.width * 0.5f;
    float right = state.x + state.width * 0.5f;

    rd.SetRect(left, top, right, bottom);
  }
  else
  {
    float top = state.y;
    float bottom = state.y + state.height;
    float left = state.x;
    float right = state.x + state.width;

    rd.SetRect(left, top, right, bottom);
  }

  CRenderSystemGLES* renderSystem =
      dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  renderSystem->EnableGUIShader(ShaderMethodGLES::SM_TEXTURE_NOBLEND);
  GLint depthLoc = renderSystem->GUIShaderGetDepth();

  // Tell the shader this texture is premultiplied so its limited-range
  // conversion scales the +16/255 offset by alpha; without this, transparent
  // PMA texels (alpha=0, rgb=0) would emit (0.063, 0.063, 0.063, 0) which the
  // PMA blend would write straight into dst, leaking a constant brightening
  // across the bitmap quad. CGLESShader::OnEnabled resets this to 0.0 every
  // time a shader is bound, so non-PMA consumers stay on straight-alpha math.
  if (m_pma)
    glUniform1f(renderSystem->GUIShaderGetPma(), 1.0f);

  glUniform1f(depthLoc, 1.0f);

  const CRect texCoords(0.0f, 0.0f, m_u, m_v);
  renderSystem->DrawGUIQuad(rd, &texCoords);
  CRenderSystemBase::m_GUIElementCount++;

  renderSystem->DisableGUIShader();

  glDisable(GL_BLEND);

  glBindTexture(GL_TEXTURE_2D, 0);
}
