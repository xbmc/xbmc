if(TARGET ${APP_NAME_LC}::OpenGLES)
  set(SOURCES RenderSystemGLES.cpp
              ScreenshotSurfaceGLES.cpp
              GainMapShaderGLES.cpp
              GLESShader.cpp
              GuiCompositeGLES.cpp
              GuiCompositeShaderGLES.cpp)

  set(HEADERS RenderSystemGLES.h
              GUIStencilGLES.h
              ScreenshotSurfaceGLES.h
              GainMapShaderGLES.h
              GLESShader.h
              GuiCompositeGLES.h
              GuiCompositeShaderGLES.h)

if("webos" IN_LIST CORE_PLATFORM_NAME_LC)
  list(APPEND HEADERS RenderSystemGLESWebOS.h)
endif()

  if("gbm" IN_LIST CORE_PLATFORM_NAME_LC OR "wayland" IN_LIST CORE_PLATFORM_NAME_LC)
    list(APPEND SOURCES PageDrawerGLES.cpp)
    list(APPEND HEADERS PageDrawerGLES.h)
  endif()

  core_add_library(rendering_gles)
endif()
