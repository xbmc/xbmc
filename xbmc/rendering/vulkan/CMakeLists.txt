set(SOURCES VulkanCapabilities.cpp
            VulkanDebug.cpp
            VulkanDevice.cpp
            VulkanRenderTarget.cpp
            VulkanResources.cpp)

set(HEADERS VertexBuffer.h
            VulkanCapabilities.h
            VulkanDebug.h
            VulkanDevice.h
            VulkanRenderTarget.h
            VulkanResources.h)

core_add_library(rendering_vulkan)
