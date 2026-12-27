/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoSettings.h"
#include "guilib/Shader.h"
#include "utils/Geometry.h"

#include <array>

#include "system_gl.h"

namespace Shaders {

namespace GLES
{
class BaseVideoFilterShader : public CGLSLShaderProgram
{
public:
  BaseVideoFilterShader();
  void OnCompiledAndLinked() override;
  bool OnEnabled() override;
  virtual void SetSourceTexture(GLint ytex) { m_sourceTexUnit = ytex; }
  virtual void SetWidth(int w)
  {
    m_width = w;
    m_stepX = w > 0 ? 1.0f / w : 0;
  }
  virtual void SetHeight(int h)
  {
    m_height = h;
    m_stepY = h > 0 ? 1.0f / h : 0;
  }
  virtual bool GetTextureFilter(GLint& filter) { return false; }
  virtual GLint GetVertexLoc() { return m_hVertex; }
  virtual GLint GetcoordLoc() { return m_hcoord; }
  virtual void SetMatrices(const GLfloat* p, const GLfloat* m)
  {
    m_proj = p;
    m_model = m;
  }
  virtual void SetAlpha(GLfloat alpha) { m_alpha = alpha; }

  // Maps the vertex positions, for instance a unit quad (see KODI::UTILS::GL::QuadTransform()).
  void SetQuadTransform(const std::array<GLfloat, 16>& transform) { m_quad = transform; }
  // The texture coordinates span rect.
  void SetTextureRect(const CRect& rect) { m_texRect = rect; }
  // Output size for shaders whose constants depend on the render target.
  virtual void SetOutputSize(float w, float h) {}
  // Low-contrast limit for scalers with a bilinear fast path.
  virtual void SetBilinearLimit(float limit) {}

protected:
  int m_width;
  int m_height;
  float m_stepX;
  float m_stepY;
  GLint m_sourceTexUnit = 0;

  // shader attribute handles
  GLint m_hSourceTex = 0;
  GLint m_hStepXY = 0;

  GLint m_hVertex = -1;
  GLint m_hcoord = -1;
  GLint m_hProj = -1;
  GLint m_hModel = -1;
  GLint m_hAlpha = -1;
  GLint m_hQuad = -1;
  GLint m_hTexRect = -1;

  const GLfloat* m_proj;
  const GLfloat* m_model;
  GLfloat m_alpha = -1;
  std::array<GLfloat, 16> m_quad{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  CRect m_texRect{0, 0, 1, 1};
  };

  class ConvolutionFilterShader : public BaseVideoFilterShader
  {
  public:
    ConvolutionFilterShader(ESCALINGMETHOD method, bool dither = false);
    ~ConvolutionFilterShader() override;
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;
    void OnDisabled() override;
    void Free();

    bool GetTextureFilter(GLint& filter) override { filter = GL_NEAREST; return true; }

    void SetDitherUniforms(bool enabled,
                           GLuint ditherTex,
                           unsigned int ditherDepth,
                           int ditherSize);

  protected:
    // kernel textures
    GLuint m_kernelTex1 = 0;

    // shader handles to kernel textures
    GLint m_hKernTex = -1;

    ESCALINGMETHOD m_method;
    bool m_floattex; //if float textures are supported
    GLint m_internalformat;

    // dithering
    bool m_dither = false;
    bool m_ditherEnabled = false;
    GLint m_hDitherEnabled = -1;
    GLint m_hDither = -1;
    GLint m_hDitherQuant = -1;
    GLint m_hDitherSize = -1;
    GLuint m_ditherTex = 0;
    unsigned int m_ditherDepth = 0;
    int m_ditherSize = 0;
  };

  class DefaultFilterShader : public BaseVideoFilterShader
  {
    public:
      void OnCompiledAndLinked() override;
      bool OnEnabled() override;
  };

  // AMD FidelityFX Super Resolution 1.0 EASU upscale pass.
  // Replaces the convolution scaling pass: reads source-resolution RGB,
  // writes edge-adaptive upscaled output at the destination size.
  class FSREASUFilterShader : public BaseVideoFilterShader
  {
  public:
    FSREASUFilterShader();
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;
    bool GetTextureFilter(GLint& filter) override
    {
      filter = GL_NEAREST;
      return true;
    }
    void SetOutputSize(float w, float h) override;
    // Contrast below which EASU reduces to bilinear; raising it skips the
    // outer taps in low-contrast (mostly noise) regions.
    void SetBilinearLimit(float limit) override { m_bilinearLimit = limit; }

  protected:
    void UpdateConstants();

    float m_outWidth = 0.0f;
    float m_outHeight = 0.0f;
    float m_bilinearLimit = 1.0f / 256.0f;

    GLint m_hCon0 = -1;
    GLint m_hBilinearLimit = -1;
    GLint m_hOutSize = -1;

    float m_con0[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  };

  // AMD FidelityFX Super Resolution 1.0 RCAS sharpening pass.
  // Operates 1:1 at output resolution on the EASU result.
  class FSRRCASFilterShader : public BaseVideoFilterShader
  {
  public:
    FSRRCASFilterShader();
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;
    bool GetTextureFilter(GLint& filter) override
    {
      filter = GL_NEAREST;
      return true;
    }
    void SetOutputSize(float w, float h) override;
    void SetSharpness(float sharpness) { m_sharpness = sharpness; }

  protected:
    float m_outWidth = 0.0f;
    float m_outHeight = 0.0f;
    float m_sharpness = 0.2f;

    GLint m_hSharpness = -1;
    GLint m_hInSize = -1;
    GLint m_hOutSize = -1;
  };

  } // namespace GLES
} // end namespace

