/*
 *  Copyright (c) 2007 d4rk
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoFilterShaderGLES.h"

#include "ConvolutionKernels.h"
#include "ServiceBroker.h"
#include "rendering/GLExtensions.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "utils/GLUtils.h"
#include "utils/log.h"

#include <math.h>
#include <string>

using namespace Shaders::GLES;

//////////////////////////////////////////////////////////////////////
// BaseVideoFilterShader - base class for video filter shaders
//////////////////////////////////////////////////////////////////////

BaseVideoFilterShader::BaseVideoFilterShader()
{
  m_width = 1;
  m_height = 1;
  m_stepX = 0;
  m_stepY = 0;

  m_proj = nullptr;
  m_model = nullptr;

  VertexShader()->LoadSource("gles_videofilter.vert");

  PixelShader()->LoadSource("gles_videofilter.frag");
}

void BaseVideoFilterShader::OnCompiledAndLinked()
{
  m_hVertex = glGetAttribLocation(ProgramHandle(),  "m_attrpos");
  m_hcoord = glGetAttribLocation(ProgramHandle(),  "m_attrcord");
  m_hAlpha  = glGetUniformLocation(ProgramHandle(), "m_alpha");
  m_hProj  = glGetUniformLocation(ProgramHandle(), "m_proj");
  m_hModel = glGetUniformLocation(ProgramHandle(), "m_model");
  m_hQuad = glGetUniformLocation(ProgramHandle(), "m_quad");
  m_hTexRect = glGetUniformLocation(ProgramHandle(), "m_texRect");
}

bool BaseVideoFilterShader::OnEnabled()
{
  glUniformMatrix4fv(m_hProj,  1, GL_FALSE, m_proj);
  glUniformMatrix4fv(m_hModel, 1, GL_FALSE, m_model);
  glUniform1f(m_hAlpha, m_alpha);
  glUniformMatrix4fv(m_hQuad, 1, GL_FALSE, m_quad.data());
  glUniform4f(m_hTexRect, m_texRect.x1, m_texRect.y1, m_texRect.Width(), m_texRect.Height());
  return true;
}

ConvolutionFilterShader::ConvolutionFilterShader(ESCALINGMETHOD method, bool dither)
{
  m_method = method;
  m_dither = dither;

  std::string shadername;
  std::string defines;

  if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_color_buffer_float))
  {
    m_floattex = true;
  }
  else
  {
    m_floattex = false;
  }

  if (m_method == VS_SCALINGMETHOD_CUBIC_B_SPLINE ||
      m_method == VS_SCALINGMETHOD_CUBIC_MITCHELL ||
      m_method == VS_SCALINGMETHOD_CUBIC_CATMULL ||
      m_method == VS_SCALINGMETHOD_CUBIC_0_075 ||
      m_method == VS_SCALINGMETHOD_CUBIC_0_1 ||
      m_method == VS_SCALINGMETHOD_LANCZOS2 ||
      m_method == VS_SCALINGMETHOD_SPLINE36_FAST ||
      m_method == VS_SCALINGMETHOD_LANCZOS3_FAST)
  {
    shadername = "gles_convolution-4x4.frag";
  }
  else if (m_method == VS_SCALINGMETHOD_SPLINE36 ||
           m_method == VS_SCALINGMETHOD_LANCZOS3)
  {
    shadername = "gles_convolution-6x6.frag";
  }

  if (m_floattex)
  {
    m_internalformat = GL_RGBA16F_EXT;
    defines = "#define HAS_FLOAT_TEXTURE\n";
  }
  else
  {
    m_internalformat = GL_RGBA;
  }

  if (m_dither)
    defines += "#define XBMC_DITHER\n";

  CLog::Log(LOGDEBUG, "GLES: using scaling method: {}",
            fmt::formatter<ESCALINGMETHOD>::ToString(m_method));
  CLog::Log(LOGDEBUG, "GLES: using shader: {}", shadername);

  PixelShader()->LoadSource(shadername, defines);
  PixelShader()->InsertSource("gles_dither_uniforms.frag", "void main()");
  PixelShader()->InsertSource("gles_dither_body.frag", "gl_FragColor");
}

ConvolutionFilterShader::~ConvolutionFilterShader()
{
  Free();
}

void ConvolutionFilterShader::OnCompiledAndLinked()
{
  BaseVideoFilterShader::OnCompiledAndLinked();

  // obtain shader attribute handles on successful compilation
  m_hSourceTex = glGetUniformLocation(ProgramHandle(), "img");
  m_hStepXY    = glGetUniformLocation(ProgramHandle(), "stepxy");
  m_hKernTex   = glGetUniformLocation(ProgramHandle(), "kernelTex");

  if (m_dither)
  {
    m_hDitherEnabled = glGetUniformLocation(ProgramHandle(), "m_ditherEnabled");
    m_hDither = glGetUniformLocation(ProgramHandle(), "m_dither");
    m_hDitherQuant = glGetUniformLocation(ProgramHandle(), "m_ditherquant");
    m_hDitherSize = glGetUniformLocation(ProgramHandle(), "m_dithersize");
  }

  CConvolutionKernel kernel(m_method, 256);

  if (m_kernelTex1)
  {
    glDeleteTextures(1, &m_kernelTex1);
    m_kernelTex1 = 0;
  }

  glGenTextures(1, &m_kernelTex1);

  if ((m_kernelTex1<=0))
  {
    CLog::Log(LOGERROR, "GL: ConvolutionFilterShader: Error creating kernel texture");
    return;
  }

  //make a kernel texture on GL_TEXTURE2 and set clamping and interpolation
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, m_kernelTex1);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

  //if float textures are supported, we can load the kernel as a float texture
  //if not we load it as 8 bit unsigned which gets converted back to float in the shader
  GLenum  format;
  GLvoid* data;
  if (m_floattex)
  {
    format = GL_FLOAT;
    data   = (GLvoid*)kernel.GetFloatPixels();
  }
  else
  {
    format = GL_UNSIGNED_BYTE;
    data   = (GLvoid*)kernel.GetUint8Pixels();
  }

  //upload as 2D texture with height of 1
  glTexImage2D(GL_TEXTURE_2D, 0, m_internalformat, kernel.GetSize(), 1, 0, GL_RGBA, format, data);

  glActiveTexture(GL_TEXTURE0);

  VerifyGLState();
}

void ConvolutionFilterShader::SetDitherUniforms(bool enabled,
                                                GLuint ditherTex,
                                                unsigned int ditherDepth,
                                                int ditherSize)
{
  m_ditherEnabled = enabled;
  m_ditherTex = ditherTex;
  m_ditherDepth = ditherDepth;
  m_ditherSize = ditherSize;
}

bool ConvolutionFilterShader::OnEnabled()
{
  BaseVideoFilterShader::OnEnabled();

  // set shader attributes once enabled
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, m_kernelTex1);

  glActiveTexture(GL_TEXTURE0);
  glUniform1i(m_hSourceTex, m_sourceTexUnit);
  glUniform1i(m_hKernTex, 2);
  glUniform2f(m_hStepXY, m_stepX, m_stepY);
  VerifyGLState();

  if (m_dither && m_ditherTex)
  {
    glUniform1f(m_hDitherEnabled, m_ditherEnabled ? 1.0f : 0.0f);
    glUniform1i(m_hDither, 3);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, m_ditherTex);
    glActiveTexture(GL_TEXTURE0);
    glUniform1f(m_hDitherQuant, (1 << m_ditherDepth) - 1.0f);
    glUniform2f(m_hDitherSize, static_cast<float>(m_ditherSize), static_cast<float>(m_ditherSize));
    VerifyGLState();
  }

  return true;
}

void ConvolutionFilterShader::OnDisabled()
{
  if (m_dither && m_ditherTex)
  {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
}

void ConvolutionFilterShader::Free()
{
  if (m_kernelTex1)
    glDeleteTextures(1, &m_kernelTex1);
  m_kernelTex1 = 0;
  BaseVideoFilterShader::Free();
}

void DefaultFilterShader::OnCompiledAndLinked()
{
  BaseVideoFilterShader::OnCompiledAndLinked();

  m_hSourceTex = glGetUniformLocation(ProgramHandle(), "img");
}

bool DefaultFilterShader::OnEnabled()
{
  BaseVideoFilterShader::OnEnabled();

  glUniform1i(m_hSourceTex, m_sourceTexUnit);
  VerifyGLState();
  return true;
}

//////////////////////////////////////////////////////////////////////
// AMD FidelityFX Super Resolution 1.0 — EASU upscale pass
//////////////////////////////////////////////////////////////////////

FSREASUFilterShader::FSREASUFilterShader()
{
  VertexShader()->LoadSource("gles310_fsr.vert");
  PixelShader()->LoadSource("gles310_fsr_easu.frag");
}

void FSREASUFilterShader::OnCompiledAndLinked()
{
  BaseVideoFilterShader::OnCompiledAndLinked();

  m_hSourceTex = glGetUniformLocation(ProgramHandle(), "img");
  m_hCon0 = glGetUniformLocation(ProgramHandle(), "uCon0");
  m_hBilinearLimit = glGetUniformLocation(ProgramHandle(), "uBilinearLimit");
  m_hOutSize = glGetUniformLocation(ProgramHandle(), "m_outSize");
}

void FSREASUFilterShader::SetOutputSize(float w, float h)
{
  m_outWidth = w;
  m_outHeight = h;
}

void FSREASUFilterShader::UpdateConstants()
{
  // FsrEasuCon() from the reference implementation, with input viewport
  // covering the full input texture (no dynamic resolution scaling).
  const float inW = static_cast<float>(m_width);
  const float inH = static_cast<float>(m_height);
  const float outW = m_outWidth;
  const float outH = m_outHeight;

  if (inW <= 0.0f || inH <= 0.0f || outW <= 0.0f || outH <= 0.0f)
    return;

  m_con0[0] = inW / outW;
  m_con0[1] = inH / outH;
  m_con0[2] = 0.5f * inW / outW - 0.5f;
  m_con0[3] = 0.5f * inH / outH - 0.5f;
}

bool FSREASUFilterShader::OnEnabled()
{
  BaseVideoFilterShader::OnEnabled();

  UpdateConstants();

  glUniform1i(m_hSourceTex, m_sourceTexUnit);
  glUniform4f(m_hCon0, m_con0[0], m_con0[1], m_con0[2], m_con0[3]);
  glUniform1f(m_hBilinearLimit, m_bilinearLimit);
  glUniform2f(m_hOutSize, m_outWidth, m_outHeight);
  VerifyGLState();
  return true;
}

//////////////////////////////////////////////////////////////////////
// AMD FidelityFX Super Resolution 1.0 — RCAS sharpening pass
//////////////////////////////////////////////////////////////////////

FSRRCASFilterShader::FSRRCASFilterShader()
{
  VertexShader()->LoadSource("gles310_fsr.vert");
  PixelShader()->LoadSource("gles310_fsr_rcas.frag");
}

void FSRRCASFilterShader::OnCompiledAndLinked()
{
  BaseVideoFilterShader::OnCompiledAndLinked();

  m_hSourceTex = glGetUniformLocation(ProgramHandle(), "img");
  m_hSharpness = glGetUniformLocation(ProgramHandle(), "uSharpness");
  m_hInSize = glGetUniformLocation(ProgramHandle(), "uInSize");
  m_hOutSize = glGetUniformLocation(ProgramHandle(), "m_outSize");
}

void FSRRCASFilterShader::SetOutputSize(float w, float h)
{
  m_outWidth = w;
  m_outHeight = h;
}

bool FSRRCASFilterShader::OnEnabled()
{
  BaseVideoFilterShader::OnEnabled();

  glUniform1i(m_hSourceTex, m_sourceTexUnit);
  // FsrRcasCon(): the shader uniform carries exp2(-sharpness).
  glUniform1f(m_hSharpness, exp2f(-m_sharpness));
  // Input is the output-resolution EASU result, sampled 1:1.
  glUniform2f(m_hInSize, m_outWidth, m_outHeight);
  glUniform2f(m_hOutSize, m_outWidth, m_outHeight);
  VerifyGLState();
  return true;
}
