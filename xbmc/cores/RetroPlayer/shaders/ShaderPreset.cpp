/*
 *  Copyright (C) 2017-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ShaderPreset.h"

#include "IShader.h"
#include "IShaderLut.h"
#include "IShaderTexture.h"
#include "ServiceBroker.h"
#include "ShaderPresetFactory.h"
#include "cores/RetroPlayer/rendering/RenderContext.h"
#include "games/GameServices.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <cmath>

using namespace KODI::SHADER;

CShaderPreset::CShaderPreset(RETRO::CRenderContext& context,
                             unsigned videoWidth,
                             unsigned videoHeight)
  : m_context(context),
    m_videoSize(videoWidth, videoHeight)
{
}

CShaderPreset::~CShaderPreset()
{
  DisposeShaders();
}

bool CShaderPreset::ReadPresetFile(const std::string& presetPath)
{
  return CServiceBroker::GetGameServices().VideoShaders().LoadPreset(presetPath, *this);
}

bool CShaderPreset::RenderUpdate(IShaderTexture& sourceTexture, IShaderTexture& targetTexture)
{
  // Save the viewport
  CRect viewPort;
  m_context.GetViewPort(viewPort);

  // Handle target resizing
  UpdateOutputSize({targetTexture.GetWidth(), targetTexture.GetHeight()});

  // Update shaders/shader textures if required
  if (!Update())
    return false;

  if (!PrepareParameters(sourceTexture))
    return false;

  // Apply all passes
  IShaderTexture* currentTexture = &sourceTexture;
  const auto numPasses = static_cast<unsigned int>(m_pShaders.size());
  for (unsigned shaderIdx = 0; shaderIdx < numPasses; ++shaderIdx)
  {
    IShader& shader = *m_pShaders[shaderIdx];
    IShaderTexture& texture =
        shaderIdx + 1 == numPasses ? targetTexture : *m_pShaderTextures[shaderIdx];
    RenderShader(shader, *currentTexture, texture);
    currentTexture = &texture;
  }

  // Restore our viewport
  m_context.SetViewPort(viewPort);
  m_context.SetScissors(viewPort);

  // Frames played in reverse still pass
  m_frameCount += static_cast<float>(std::abs(m_speed));
  return true;
}

void CShaderPreset::SetVideoSize(unsigned int videoWidth, unsigned int videoHeight)
{
  if (videoWidth != static_cast<unsigned int>(m_videoSize.x) ||
      videoHeight != static_cast<unsigned int>(m_videoSize.y))
  {
    m_videoSize = {videoWidth, videoHeight};
    m_bPresetNeedsUpdate = true;
  }
}

bool CShaderPreset::SetShaderPreset(const std::string& shaderPresetPath)
{
  auto updateFailed = [this](const std::string& msg)
  {
    m_failedPaths.insert(m_presetPath);
    CLog::Log(LOGWARNING, "CShaderPreset::SetShaderPreset: {}: preset={}", msg, m_presetPath);
    DisposeShaders();
    return false;
  };

  if (shaderPresetPath != m_presetPath)
    m_parameterValues.clear();

  m_presetPath = shaderPresetPath;

  if (m_presetPath.empty())
    // No preset should load, just return false, we shouldn't add "" to the failed paths
    return false;

  if (!ReadPresetFile(m_presetPath))
  {
    CLog::Log(LOGERROR, "CShaderPreset::SetShaderPreset: Couldn't read shader files for {}",
              m_presetPath);
    return false;
  }

  if (!HasPathFailed(m_presetPath))
  {
    if (!CreateShaders())
      return updateFailed("Failed to initialize shaders");

    if (!CreateLayouts())
      return updateFailed("Failed to create layouts");

    if (!CreateBuffers())
      return updateFailed("Failed to initialize buffers");

    if (!CreateSamplers())
      return updateFailed("Failed to create samplers");
  }

  if (m_pShaders.empty())
    return false;

  if (!m_parameterValues.empty())
  {
    for (const auto& shader : m_pShaders)
      shader->SetParameterValues(m_parameterValues);
  }

  m_bPresetNeedsUpdate = true;
  return true;
}

void CShaderPreset::SetParameterValues(const ShaderParameterMap& values)
{
  m_parameterValues = values;

  for (const auto& shader : m_pShaders)
    shader->SetParameterValues(m_parameterValues);
}

const std::string& CShaderPreset::GetShaderPreset() const
{
  return m_presetPath;
}

bool CShaderPreset::Update()
{
  auto updateFailed = [this](const std::string& msg)
  {
    m_failedPaths.insert(m_presetPath);
    CLog::Log(LOGWARNING, "CShaderPreset::Update: {}: preset={}", msg, m_presetPath);
    DisposeShaders();
    return false;
  };

  if (m_bPresetNeedsUpdate && !HasPathFailed(m_presetPath))
  {
    if (!CreateShaderTextures())
      return updateFailed("A shader texture failed to init");

    // Each pass except the last one must have its own texture and the opposite is also true
    if (m_pShaders.size() != m_pShaderTextures.size() + 1)
      return updateFailed("A shader or texture failed to init");
  }

  m_bPresetNeedsUpdate = false;
  return true;
}

void CShaderPreset::UpdateOutputSize(const float2 outputSize)
{
  if (outputSize != m_outputSize)
  {
    m_outputSize = outputSize;

    // Notify the last pass of new output size
    if (!m_pShaders.empty())
    {
      m_pShaders.back()->SetSizes(outputSize);
      m_pShaders.back()->UpdateMVP();
    }

    // If intermediate textures depend on output size, full update is needed
    if (m_bTexturesNeedSizeUpdate)
      m_bPresetNeedsUpdate = true;
  }
}

void CShaderPreset::UpdateMVPs()
{
  for (std::unique_ptr<IShader>& videoShader : m_pShaders)
    videoShader->UpdateMVP();
}

bool CShaderPreset::PrepareParameters(IShaderTexture& sourceTexture)
{
  // Prepare parameters for all shader passes
  const auto numPasses = static_cast<unsigned int>(m_pShaders.size());
  for (unsigned int shaderIdx = 0; shaderIdx < numPasses; ++shaderIdx)
  {
    std::unique_ptr<IShader>& videoShader = m_pShaders[shaderIdx];
    if (!videoShader->PrepareParameters(sourceTexture, m_pShaderTextures, m_pShaders,
                                        static_cast<uint64_t>(m_frameCount)))
      return false;
  }
  return true;
}

void CShaderPreset::CalculateScaledSize(const KODI::SHADER::ShaderPass& pass,
                                        const float2& prevSize,
                                        float2& scaledSize)
{
  switch (pass.fbo.scaleX.scaleType)
  {
    case ScaleType::ABSOLUTE_SCALE:
      scaledSize.x = static_cast<float>(pass.fbo.scaleX.abs);
      break;
    case ScaleType::VIEWPORT:
      scaledSize.x =
          pass.fbo.scaleX.scale != 0.0f ? pass.fbo.scaleX.scale * m_outputSize.x : m_outputSize.x;
      m_bTexturesNeedSizeUpdate = true;
      break;
    case ScaleType::INPUT:
    default:
      scaledSize.x =
          pass.fbo.scaleX.scale != 0.0f ? pass.fbo.scaleX.scale * prevSize.x : prevSize.x;
      break;
  }

  switch (pass.fbo.scaleY.scaleType)
  {
    case ScaleType::ABSOLUTE_SCALE:
      scaledSize.y = static_cast<float>(pass.fbo.scaleY.abs);
      break;
    case ScaleType::VIEWPORT:
      scaledSize.y =
          pass.fbo.scaleY.scale != 0.0f ? pass.fbo.scaleY.scale * m_outputSize.y : m_outputSize.y;
      m_bTexturesNeedSizeUpdate = true;
      break;
    case ScaleType::INPUT:
    default:
      scaledSize.y =
          pass.fbo.scaleY.scale != 0.0f ? pass.fbo.scaleY.scale * prevSize.y : prevSize.y;
      break;
  }

  // The pass renders to a texture of whole pixels, so its shaders must be
  // given that size rather than a fractional one
  scaledSize.x = std::floor(scaledSize.x);
  scaledSize.y = std::floor(scaledSize.y);
}

void CShaderPreset::DisposeShaders()
{
  DisposeShaderTextures();

  m_pShaders.clear();
  m_luts.clear();
  m_passes.clear();
}

void CShaderPreset::ReleaseTextures()
{
  for (const auto& shader : m_pShaders)
    shader->ReleaseTextureReferences();

  DisposeShaderTextures();
  for (const auto& lut : m_luts)
    lut->ReleaseTexture();

  m_bPresetNeedsUpdate = true;
}

void CShaderPreset::DisposeShaderTextures()
{
  m_pShaderTextures.clear();
}

bool CShaderPreset::HasPathFailed(const std::string& path) const
{
  return m_failedPaths.contains(path);
}

ShaderParameterMap CShaderPreset::GetShaderParameters(
    const std::vector<ShaderParameter>& parameters) const
{
  // Parameters belong to the whole preset, not just the pass that declares
  // them with "#pragma parameter"
  ShaderParameterMap shaderParams;

  for (const ShaderParameter& parameter : parameters)
  {
    // The add-on has already handled parsing and overwriting default
    // parameter values from the preset file. The final value we
    // should use is in the 'current' field.
    shaderParams[parameter.strId] = parameter.current;
  }

  return shaderParams;
}
