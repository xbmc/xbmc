set(SOURCES CaptureBlit.cpp
            CaptureConvert.cpp
            CaptureHandle.cpp
            CaptureMetadata.cpp
            CaptureReadback.cpp
            CaptureService.cpp)

set(HEADERS CaptureBlit.h
            CaptureConvert.h
            CaptureHandle.h
            CaptureMetadata.h
            CapturePixels.h
            CaptureReadback.h
            CaptureRequest.h
            CaptureService.h
            CaptureTypes.h)

if(TARGET ${APP_NAME_LC}::OpenGl OR TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES CaptureBlitGL.cpp)
  list(APPEND HEADERS CaptureBlitGL.h)
endif()

if(TARGET ${APP_NAME_LC}::Vulkan)
  list(APPEND SOURCES CaptureBlitVulkan.cpp)
  list(APPEND HEADERS CaptureBlitVulkan.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL windows OR CORE_SYSTEM_NAME STREQUAL windowsstore)
  list(APPEND SOURCES CaptureBlitDX.cpp)
  list(APPEND HEADERS CaptureBlitDX.h)
endif()

core_add_library(rendering_capture)
