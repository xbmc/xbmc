if(TARGET ${APP_NAME_LC}::Vulkan)
  set(SOURCES TestTextureVulkan.cpp
              TestVulkanShader.cpp
  )

  core_add_test_library(rendering_vulkan_test)
endif()
