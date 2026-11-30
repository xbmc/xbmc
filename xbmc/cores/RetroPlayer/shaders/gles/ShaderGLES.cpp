/*
 *  Copyright (C) 2019-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ShaderGLES.h"

#include "ShaderTextureGLES.h"
#include "ShaderTextureGLESRef.h"
#include "ShaderUtilsGLES.h"
#include "application/Application.h"
#include "cores/RetroPlayer/rendering/RenderContext.h"
#include "cores/RetroPlayer/shaders/IShaderLut.h"
#include "cores/RetroPlayer/shaders/ShaderUtils.h"
#include "rendering/gl/RenderSystemGL.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

using namespace KODI::SHADER;

namespace
{
// Shaders take the frame count at medium precision on GLES, which need not
// reach past 2^15 and on some drivers is a 16-bit float. A count past 65504
// is then infinite, and the picture goes black after 18 minutes at 60 fps.
constexpr uint64_t MEDIUMP_FRAME_COUNT_LIMIT = 1 << 15;
} // namespace

CShaderGLES::CShaderGLES() = default;

CShaderGLES::~CShaderGLES()
{
  Delete();
}

bool CShaderGLES::Create(unsigned int passIdx,
                         std::string passAlias,
                         std::string shaderPath,
                         std::string shaderSource,
                         ShaderParameterMap shaderParameters,
                         std::vector<std::shared_ptr<IShaderLut>> luts,
                         unsigned int frameCountMod)
{
  if (shaderPath.empty())
  {
    CLog::Log(LOGERROR, "CShaderGLES::Create: Can't load empty shader path");
    return false;
  }

  m_passIdx = passIdx;
  m_passAlias = std::move(passAlias);
  m_shaderPath = std::move(shaderPath);
  m_shaderSource = CShaderUtils::StripParameterPragmas(std::move(shaderSource));
  m_presetParameters = shaderParameters;
  m_shaderParameters = std::move(shaderParameters);
  m_luts = std::move(luts);
  m_frameCountMod = frameCountMod;
  m_shaderProgram = glCreateProgram();

  std::string defineVersion = CShaderUtilsGLES::GetGLSLVersion(m_shaderSource);
  std::string defineVertex = "#define VERTEX\n#define PARAMETER_UNIFORM\n";
  std::string defineFragment = "#define FRAGMENT\n#define PARAMETER_UNIFORM\n";
  std::string vertexShaderSourceStr = defineVersion + defineVertex + m_shaderSource;
  std::string fragmentShaderSourceStr = defineVersion + defineFragment + m_shaderSource;
  const GLchar* vertexShaderSource = vertexShaderSourceStr.c_str();
  const GLchar* fragmentShaderSource = fragmentShaderSourceStr.c_str();

  GLint status;
  GLuint vShader;
  GLuint fShader;

  vShader = glCreateShader(GL_VERTEX_SHADER);
  glShaderSource(vShader, 1, &vertexShaderSource, nullptr);
  glCompileShader(vShader);
  glGetShaderiv(vShader, GL_COMPILE_STATUS, &status);

  if (status == GL_FALSE)
  {
    GLint maxLength = 0;
    glGetShaderiv(vShader, GL_INFO_LOG_LENGTH, &maxLength);
    std::vector<GLchar> errorLog(maxLength);
    glGetShaderInfoLog(vShader, maxLength, &maxLength, errorLog.data());
    CLog::Log(
        LOGERROR,
        "CShaderGLES::Create: Failed to compile vertex shader: pass={}, alias={}, shader={}\n{}",
        m_passIdx, m_passAlias.empty() ? "<none>" : m_passAlias, m_shaderPath,
        std::string(errorLog.begin(), errorLog.end()));
    glDeleteShader(vShader);
    return false;
  }

  fShader = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(fShader, 1, &fragmentShaderSource, nullptr);
  glCompileShader(fShader);
  glGetShaderiv(fShader, GL_COMPILE_STATUS, &status);

  if (status == GL_FALSE)
  {
    GLint maxLength = 0;
    glGetShaderiv(fShader, GL_INFO_LOG_LENGTH, &maxLength);
    std::vector<GLchar> errorLog(maxLength);
    glGetShaderInfoLog(fShader, maxLength, &maxLength, errorLog.data());
    CLog::Log(
        LOGERROR,
        "CShaderGLES::Create: Failed to compile fragment shader: pass={}, alias={}, shader={}\n{}",
        m_passIdx, m_passAlias.empty() ? "<none>" : m_passAlias, m_shaderPath,
        std::string(errorLog.begin(), errorLog.end()));
    glDeleteShader(vShader);
    glDeleteShader(fShader);
    return false;
  }

  glAttachShader(m_shaderProgram, vShader);
  glAttachShader(m_shaderProgram, fShader);

  glBindAttribLocation(m_shaderProgram, 0, "VertexCoord");
  glBindAttribLocation(m_shaderProgram, 1, "COLOR");
  glBindAttribLocation(m_shaderProgram, 2, "TexCoord");

  glLinkProgram(m_shaderProgram);

  glDeleteShader(vShader);
  glDeleteShader(fShader);

  glGetProgramiv(m_shaderProgram, GL_LINK_STATUS, &status);

  if (status == GL_FALSE)
  {
    GLint maxLength = 0;
    glGetProgramiv(m_shaderProgram, GL_INFO_LOG_LENGTH, &maxLength);
    std::vector<GLchar> errorLog(maxLength);
    glGetProgramInfoLog(m_shaderProgram, maxLength, &maxLength, errorLog.data());
    CLog::Log(
        LOGERROR,
        "CShaderGLES::Create: Failed to link shader program: pass={}, alias={}, shader={}\n{}",
        m_passIdx, m_passAlias.empty() ? "<none>" : m_passAlias, m_shaderPath,
        std::string(errorLog.begin(), errorLog.end()));
    return false;
  }

  glUseProgram(m_shaderProgram);

  GetUniformLocs();

  GLint paramLoc = glGetUniformLocation(m_shaderProgram, "Texture");
  glUniform1i(paramLoc, 0);

  const GLubyte idx[4] = {0, 1, 3, 2}; // Determines order of triangle strip

  // Set up VBO
  glGenBuffers(3, m_shaderVertexVBO.data());
  m_vertexDataSize.reset();

  glGenBuffers(1, &m_shaderIndexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_shaderIndexVBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLubyte) * 4, idx, GL_STATIC_DRAW);

  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

  glUseProgram(0);
  return true;
}

void CShaderGLES::Render(IShaderTexture& sourceTexture, IShaderTexture& targetTexture)
{
  glDisable(GL_BLEND);

  glUseProgram(m_shaderProgram);

  SetShaderParameters(sourceTexture);

  // The preset's vertex shader expects these attributes as they are, so the quad is only
  // re-uploaded when the output size changes.
  if (m_vertexDataSize != m_outputSize)
  {
    glBindBuffer(GL_ARRAY_BUFFER, m_shaderVertexVBO[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(m_VertexCoords), m_VertexCoords.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, m_shaderVertexVBO[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(m_colors), m_colors.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, m_shaderVertexVBO[2]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(m_TexCoords), m_TexCoords.data(), GL_STATIC_DRAW);
    m_vertexDataSize = m_outputSize;
  }

  glBindBuffer(GL_ARRAY_BUFFER, m_shaderVertexVBO[0]);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
  glEnableVertexAttribArray(0);

  glBindBuffer(GL_ARRAY_BUFFER, m_shaderVertexVBO[1]);
  glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
  glEnableVertexAttribArray(1);

  glBindBuffer(GL_ARRAY_BUFFER, m_shaderVertexVBO[2]);
  glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
  glEnableVertexAttribArray(2);

  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_shaderIndexVBO);

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);

  glDisableVertexAttribArray(0);
  glDisableVertexAttribArray(1);
  glDisableVertexAttribArray(2);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

  glUseProgram(0);
}

void CShaderGLES::SetSizes(const float2& nextSize,
                           const float2& prevSize,
                           const float2& prevTextureSize)
{
  m_outputSize = nextSize;

  if (prevSize.x > 0 && prevSize.y > 0)
    m_inputSize = prevSize;

  if (prevTextureSize.x > 0 && prevTextureSize.y > 0)
    m_inputTextureSize = prevTextureSize;
}

bool CShaderGLES::PrepareParameters(
    IShaderTexture& sourceTexture,
    const std::vector<std::unique_ptr<IShaderTexture>>& pShaderTextures,
    const std::vector<std::unique_ptr<IShader>>& pShaders,
    uint64_t frameCount)
{
  // Set destination rectangle size
  m_destSize = m_outputSize;

  // bottom left x,y
  m_VertexCoords[0][0] = -m_outputSize.x / 2;
  m_VertexCoords[0][1] = -m_outputSize.y / 2;
  // bottom right x,y
  m_VertexCoords[1][0] = m_outputSize.x / 2;
  m_VertexCoords[1][1] = -m_outputSize.y / 2;
  // top right x,y
  m_VertexCoords[2][0] = m_outputSize.x / 2;
  m_VertexCoords[2][1] = m_outputSize.y / 2;
  // top left x,y
  m_VertexCoords[3][0] = -m_outputSize.x / 2;
  m_VertexCoords[3][1] = m_outputSize.y / 2;

  // bottom left z, tu, tv, r, g, b
  m_VertexCoords[0][2] = 0;
  m_colors[0][0] = 0.0f;
  m_colors[0][1] = 0.0f;
  m_colors[0][2] = 0.0f;
  m_TexCoords[0][0] = 0.0f;
  m_TexCoords[0][1] = 1.0f;
  // bottom right z, tu, tv, r, g, b
  m_VertexCoords[1][2] = 0;
  m_colors[1][0] = 0.0f;
  m_colors[1][1] = 0.0f;
  m_colors[1][2] = 0.0f;
  m_TexCoords[1][0] = 1.0f;
  m_TexCoords[1][1] = 1.0f;
  // top right z, tu, tv, r, g, b
  m_VertexCoords[2][2] = 0;
  m_colors[2][0] = 0.0f;
  m_colors[2][1] = 0.0f;
  m_colors[2][2] = 0.0f;
  m_TexCoords[2][0] = 1.0f;
  m_TexCoords[2][1] = 0.0f;
  // top left z, tu, tv, r, g, b
  m_VertexCoords[3][2] = 0;
  m_colors[3][0] = 0.0f;
  m_colors[3][1] = 0.0f;
  m_colors[3][2] = 0.0f;
  m_TexCoords[3][0] = 0.0f;
  m_TexCoords[3][1] = 0.0f;

  UpdateUniformInputs(sourceTexture, pShaderTextures, pShaders, frameCount);
  return true;
}

void CShaderGLES::UpdateMVP()
{
  GLfloat xScale = 1.0f / m_outputSize.x * 2.0f;
  GLfloat yScale = -1.0f / m_outputSize.y * 2.0f;

  // Update projection matrix
  m_MVP = {{{xScale, 0, 0, 0}, {0, yScale, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
}

void CShaderGLES::Delete()
{
  glDeleteProgram(m_shaderProgram);
  m_shaderProgram = 0;

  glDeleteBuffers(1, &m_shaderIndexVBO);
  glDeleteBuffers(3, m_shaderVertexVBO.data());
  m_shaderIndexVBO = 0;
  m_shaderVertexVBO = {0, 0, 0};
  m_vertexDataSize.reset();
}

void CShaderGLES::UpdateUniformInputs(
    IShaderTexture& sourceTexture,
    const std::vector<std::unique_ptr<IShaderTexture>>& pShaderTextures,
    const std::vector<std::unique_ptr<IShader>>& pShaders,
    uint64_t frameCount)
{
  m_uniformInputs = GetInputData(frameCount);

  if (m_passIdx > 0) // Not first pass
  {
    auto& sourceGL = static_cast<CShaderTextureGLES&>(*pShaderTextures[m_passIdx - 1]);
    m_uniformFrameInputs = GetFrameInputData(sourceGL.GetTextureID());
  }
  else // First pass
  {
    auto& sourceGLRef = static_cast<CShaderTextureGLESRef&>(sourceTexture);
    m_uniformFrameInputs = GetFrameInputData(sourceGLRef.GetTextureID());
  }

  // Set frame uniforms of previous passes
  m_passesUniformFrameInputs.clear();

  for (unsigned int i = 0; i < m_passIdx + 1; ++i)
  {
    const auto& shader = static_cast<const CShaderGLES&>(*pShaders[i]);
    UniformFrameInputs frameInput = shader.GetFrameUniformInputs();
    m_passesUniformFrameInputs.emplace_back(frameInput);
  }
}

CShaderGLES::UniformInputs CShaderGLES::GetInputData(uint64_t frameCount) const
{
  if (m_frameCountMod != 0)
    frameCount %= m_frameCountMod;
  frameCount %= MEDIUMP_FRAME_COUNT_LIMIT;

  const UniformInputs input = {
      {m_inputSize}, // video_size
      {m_inputTextureSize}, // texture_size
      {m_destSize}, // output_size
      // Current frame count that can be modulo'ed
      static_cast<GLint>(frameCount), // frame_count
      // Time always flows forward
      1 // frame_direction
  };

  return input;
}

CShaderGLES::UniformFrameInputs CShaderGLES::GetFrameInputData(GLuint texture) const
{
  const UniformFrameInputs frameInput = {
      {m_inputSize}, // input_size
      {m_inputTextureSize}, // texture_size
      texture, // texture
      m_passAlias // alias
  };

  return frameInput;
}

void CShaderGLES::GetUniformLocs()
{
  m_FrameDirectionLoc = glGetUniformLocation(m_shaderProgram, "FrameDirection");
  m_FrameCountLoc = glGetUniformLocation(m_shaderProgram, "FrameCount");
  m_OutputSizeLoc = glGetUniformLocation(m_shaderProgram, "OutputSize");
  m_TextureSizeLoc = glGetUniformLocation(m_shaderProgram, "TextureSize");
  m_InputSizeLoc = glGetUniformLocation(m_shaderProgram, "InputSize");
  m_MVPMatrixLoc = glGetUniformLocation(m_shaderProgram, "MVPMatrix");
}

void CShaderGLES::SetShaderParameters(IShaderTexture& sourceTexture)
{
  // Set shader uniforms
  glUniform1i(m_FrameDirectionLoc, m_uniformInputs.frame_direction);
  glUniform1i(m_FrameCountLoc, m_uniformInputs.frame_count);
  glUniform2f(m_OutputSizeLoc, m_uniformInputs.output_size.x, m_uniformInputs.output_size.y);
  glUniform2f(m_TextureSizeLoc, m_uniformInputs.texture_size.x, m_uniformInputs.texture_size.y);
  glUniform2f(m_InputSizeLoc, m_uniformInputs.video_size.x, m_uniformInputs.video_size.y);
  glUniformMatrix4fv(m_MVPMatrixLoc, 1, GL_FALSE, reinterpret_cast<const GLfloat*>(&m_MVP));

  // Set #pragma parameters
  for (const auto& [paramName, paramValue] : m_shaderParameters)
  {
    GLint paramLoc = glGetUniformLocation(m_shaderProgram, paramName.c_str());
    glUniform1f(paramLoc, paramValue);
  }

  // Set source texture
  unsigned int textureUnit = 0;

  //! @todo Handle ref textures better
  auto* sourceGL = dynamic_cast<CShaderTextureGLES*>(&sourceTexture);
  auto* sourceGLRef = dynamic_cast<CShaderTextureGLESRef*>(&sourceTexture);

  if (sourceGL != nullptr)
  {
    sourceGL->BindToUnit(textureUnit);
    textureUnit++;

    // Regenerate source texture mipmaps
    if (sourceGL->IsMipmapped())
      glGenerateMipmap(GL_TEXTURE_2D);
  }
  else if (sourceGLRef != nullptr)
  {
    sourceGLRef->BindToUnit(textureUnit);
    textureUnit++;
  }

  // Set lookup textures
  for (const std::shared_ptr<IShaderLut>& lut : m_luts)
  {
    auto* texture = static_cast<CGLESTexture*>(lut->GetTexture());
    if (texture != nullptr)
    {
      const GLint paramLoc = glGetUniformLocation(m_shaderProgram, lut->GetID().c_str());
      glUniform1i(paramLoc, textureUnit);
      texture->BindToUnit(textureUnit);
      textureUnit++;
    }
  }

  // Set FBO textures
  for (unsigned int i = 0; i < m_passIdx + 1; ++i)
  {
    GLint paramLoc;
    std::string paramPass = i ? "Pass" + std::to_string(i) : "Orig";
    paramLoc = glGetUniformLocation(m_shaderProgram, (paramPass + "InputSize").c_str());
    glUniform2f(paramLoc, m_passesUniformFrameInputs[i].input_size.x,
                m_passesUniformFrameInputs[i].input_size.y);
    paramLoc = glGetUniformLocation(m_shaderProgram, (paramPass + "TextureSize").c_str());
    glUniform2f(paramLoc, m_passesUniformFrameInputs[i].texture_size.x,
                m_passesUniformFrameInputs[i].texture_size.y);
    paramLoc = glGetUniformLocation(m_shaderProgram, (paramPass + "Texture").c_str());
    glUniform1i(paramLoc, textureUnit);

    if (i < m_passIdx)
    {
      std::string paramPassPrev = "PassPrev" + std::to_string(m_passIdx + 1 - i);
      paramLoc = glGetUniformLocation(m_shaderProgram, (paramPassPrev + "InputSize").c_str());
      glUniform2f(paramLoc, m_passesUniformFrameInputs[i].input_size.x,
                  m_passesUniformFrameInputs[i].input_size.y);
      paramLoc = glGetUniformLocation(m_shaderProgram, (paramPassPrev + "TextureSize").c_str());
      glUniform2f(paramLoc, m_passesUniformFrameInputs[i].texture_size.x,
                  m_passesUniformFrameInputs[i].texture_size.y);
      paramLoc = glGetUniformLocation(m_shaderProgram, (paramPassPrev + "Texture").c_str());
      glUniform1i(paramLoc, textureUnit);

      if (i > 0)
      {
        std::string paramAlias = m_passesUniformFrameInputs[i - 1].alias;
        if (!paramAlias.empty())
        {
          paramLoc = glGetUniformLocation(m_shaderProgram, (paramAlias + "InputSize").c_str());
          glUniform2f(paramLoc, m_passesUniformFrameInputs[i].input_size.x,
                      m_passesUniformFrameInputs[i].input_size.y);
          paramLoc = glGetUniformLocation(m_shaderProgram, (paramAlias + "TextureSize").c_str());
          glUniform2f(paramLoc, m_passesUniformFrameInputs[i].texture_size.x,
                      m_passesUniformFrameInputs[i].texture_size.y);
          paramLoc = glGetUniformLocation(m_shaderProgram, (paramAlias + "Texture").c_str());
          glUniform1i(paramLoc, textureUnit);
        }
      }
    }

    glActiveTexture(GL_TEXTURE0 + textureUnit);
    glBindTexture(GL_TEXTURE_2D, m_passesUniformFrameInputs[i].texture);
    textureUnit++;
  }
}

void CShaderGLES::SetParameterValues(const ShaderParameterMap& values)
{
  m_shaderParameters = m_presetParameters;

  for (auto& [paramName, paramValue] : m_shaderParameters)
  {
    if (const auto it = values.find(paramName); it != values.end())
      paramValue = it->second;
  }
}
