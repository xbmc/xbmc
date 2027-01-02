if(TARGET ${APP_NAME_LC}::Vulkan)
  set(SOURCES RenderSystemVulkan.cpp
              VulkanCapabilities.cpp
              VulkanDebug.cpp
              VulkanDevice.cpp
              VulkanRenderTarget.cpp
              VulkanResources.cpp
              VulkanShader.cpp
              VulkanShaderCompiler.cpp)

  set(HEADERS RenderSystemVulkan.h
              VertexBuffer.h
              VulkanCapabilities.h
              VulkanDebug.h
              VulkanDevice.h
              VulkanRenderTarget.h
              VulkanResources.h
              VulkanShader.h
              VulkanShaderCompiler.h
              VulkanShaders.h)

  core_add_library(rendering_vulkan)
endif()
