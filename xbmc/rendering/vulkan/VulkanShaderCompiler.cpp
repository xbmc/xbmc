/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VulkanShaderCompiler.h"

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "utils/Digest.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <shaderc/shaderc.hpp>

using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr std::string_view SHADER_DIRECTORY = "special://xbmc/system/shaders/vulkan/";
constexpr std::string_view CACHE_DIRECTORY = "special://temp/shaders/vulkan/";

bool LoadFile(const std::string& path, std::string& contents)
{
  XFILE::CFile file;
  std::vector<uint8_t> buffer;
  if (file.LoadFile(path, buffer) < 0)
    return false;

  contents.assign(buffer.begin(), buffer.end());
  return true;
}

shaderc_shader_kind GetKind(vk::ShaderStageFlagBits stage)
{
  switch (stage)
  {
    case vk::ShaderStageFlagBits::eVertex:
      return shaderc_vertex_shader;
    case vk::ShaderStageFlagBits::eFragment:
      return shaderc_fragment_shader;
    default:
      return shaderc_glsl_infer_from_source;
  }
}
} // namespace

CVulkanShaderCompiler::CVulkanShaderCompiler(uint32_t apiVersion)
  : m_apiVersion(apiVersion),
    m_compiler(std::make_unique<shaderc::Compiler>())
{
}

CVulkanShaderCompiler::~CVulkanShaderCompiler() = default;

std::vector<uint32_t> CVulkanShaderCompiler::Compile(const std::string& file,
                                                     vk::ShaderStageFlagBits stage,
                                                     const std::vector<std::string>& defines)
{
  const auto start = std::chrono::steady_clock::now();
  const auto elapsedMs = [&start]
  {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  };

  std::string source;
  if (!LoadFile(fmt::format("{}{}", SHADER_DIRECTORY, file), source))
  {
    CLog::LogF(LOGERROR, "cannot read the shader {}", file);
    return {};
  }

  const shaderc_env_version environment = m_apiVersion >= VK_API_VERSION_1_1
                                              ? shaderc_env_version_vulkan_1_1
                                              : shaderc_env_version_vulkan_1_0;

  const auto makeOptions = [&]
  {
    shaderc::CompileOptions options;
    options.SetSourceLanguage(shaderc_source_language_glsl);
    options.SetTargetEnvironment(shaderc_target_env_vulkan, environment);
    options.SetOptimizationLevel(shaderc_optimization_level_performance);
    for (const std::string& define : defines)
      options.AddMacroDefinition(define);
    return options;
  };

  shaderc::Compiler& compiler = *m_compiler;
  const auto kind = GetKind(stage);

  // the preprocessed source has the defines applied, so it is the cache key
  const auto preprocessed = compiler.PreprocessGlsl(source, kind, file.c_str(), makeOptions());
  if (preprocessed.GetCompilationStatus() != shaderc_compilation_status_success)
  {
    CLog::LogF(LOGERROR, "cannot preprocess the shader {}: {}", file,
               preprocessed.GetErrorMessage());
    return {};
  }

  // a compiler that generates another version of SPIR-V doesn't use what is cached
  unsigned int spvVersion{0};
  unsigned int spvRevision{0};
  shaderc_get_spv_version(&spvVersion, &spvRevision);

  const std::string key = KODI::UTILITY::CDigest::Calculate(
      KODI::UTILITY::CDigest::Type::SHA256,
      fmt::format(
          "{}{}{}{}.{}",
          std::string_view(preprocessed.cbegin(),
                           static_cast<size_t>(preprocessed.cend() - preprocessed.cbegin())),
          static_cast<int>(kind), static_cast<int>(environment), spvVersion, spvRevision));
  const std::string cachePath = fmt::format("{}{}.spv", CACHE_DIRECTORY, key);

  std::vector<uint8_t> cached;
  if (XFILE::CFile cacheFile; cacheFile.LoadFile(cachePath, cached) > 0 && cached.size() % 4 == 0)
  {
    std::vector<uint32_t> code(cached.size() / 4);
    std::copy_n(cached.begin(), cached.size(), reinterpret_cast<uint8_t*>(code.data()));
    CLog::LogF(LOGDEBUG, "{} from the cache in {} ms", file, elapsedMs());
    return code;
  }

  const auto compiled = compiler.CompileGlslToSpv(source, kind, file.c_str(), makeOptions());
  if (compiled.GetCompilationStatus() != shaderc_compilation_status_success)
  {
    CLog::LogF(LOGERROR, "cannot compile the shader {}: {}", file, compiled.GetErrorMessage());
    return {};
  }

  std::vector<uint32_t> code(compiled.cbegin(), compiled.cend());

  XFILE::CDirectory::Create(std::string(CACHE_DIRECTORY));
  if (XFILE::CFile cache; cache.OpenForWrite(cachePath, true))
  {
    const size_t size = code.size() * sizeof(uint32_t);
    if (cache.Write(code.data(), size) != static_cast<ssize_t>(size))
    {
      cache.Close();
      XFILE::CFile::Delete(cachePath);
    }
  }

  CLog::LogF(LOGDEBUG, "{} compiled in {} ms", file, elapsedMs());
  return code;
}
