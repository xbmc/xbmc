set(SOURCES DeviceResources.cpp
            DirectXHelper.cpp
            RenderSystemDX.cpp
            ScreenshotSurfaceWindows.cpp)

set(HEADERS DeviceResources.h
            DirectXHelper.h
            RenderContext.h
            RenderSystemDX.h
            ScreenshotSurfaceWindows.h)

if(HAS_WEB_BACKEND)
  list(APPEND SOURCES TopLayerDX.cpp)
  list(APPEND HEADERS TopLayerDX.h)
endif()

core_add_library(rendering_dx)
