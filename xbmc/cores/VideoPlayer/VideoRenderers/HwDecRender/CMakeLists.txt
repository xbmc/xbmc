if(CORE_SYSTEM_NAME STREQUAL windows OR CORE_SYSTEM_NAME STREQUAL windowsstore)
  list(APPEND SOURCES DXVAHD.cpp)
  list(APPEND SOURCES DXVAEnumeratorHD.cpp)
  list(APPEND HEADERS DXVAHD.h)
  list(APPEND HEADERS DXVAEnumeratorHD.h)
endif()

if(TARGET ${APP_NAME_LC}::VAAPI)
  if(TARGET ${APP_NAME_LC}::OpenGl)
    list(APPEND SOURCES RendererVAAPIGL.cpp)
    list(APPEND HEADERS RendererVAAPIGL.h)
  endif()
  if(TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES RendererVAAPIGLES.cpp)
    list(APPEND HEADERS RendererVAAPIGLES.h)
  endif()
  if(TARGET ${APP_NAME_LC}::EGL)
    list(APPEND SOURCES VaapiEGL.cpp)
    list(APPEND HEADERS VaapiEGL.h)
  endif()
endif()

if(TARGET ${APP_NAME_LC}::NVDEC)
  list(APPEND SOURCES NVDECTextures.cpp)
  list(APPEND HEADERS NVDECTextures.h)
  if(TARGET ${APP_NAME_LC}::OpenGl)
    list(APPEND SOURCES RendererNVDECGL.cpp)
    list(APPEND HEADERS RendererNVDECGL.h)
  endif()
  if(TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES RendererNVDECGLES.cpp)
    list(APPEND HEADERS RendererNVDECGLES.h)
  endif()
endif()

if(TARGET ${APP_NAME_LC}::VDPAU)
  list(APPEND SOURCES RendererVDPAU.cpp
                      VdpauGL.cpp)
  list(APPEND HEADERS RendererVDPAU.h
                      VdpauGL.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL osx)
  if(TARGET ${APP_NAME_LC}::OpenGl)
    list(APPEND SOURCES RendererVTBGL.cpp)
    list(APPEND HEADERS RendererVTBGL.h)
  endif()
endif()

if(CORE_SYSTEM_NAME STREQUAL darwin_embedded)
  if(TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES RendererVTBGLES.cpp)
    list(APPEND HEADERS RendererVTBGLES.h)
    if(CORE_PLATFORM_NAME_LC STREQUAL tvos)
      list(APPEND SOURCES RendererVTBDisplayLayer.mm)
      list(APPEND HEADERS RendererVTBDisplayLayer.h)
    endif()
  endif()
endif()

if(CORE_SYSTEM_NAME STREQUAL android)
  list(APPEND SOURCES RendererMediaCodec.cpp
                      RendererMediaCodecSurface.cpp)
  list(APPEND HEADERS RendererMediaCodec.h
                      RendererMediaCodecSurface.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL wasm)
  list(APPEND SOURCES RendererWasmMedia.cpp
                      RendererWebCodecs.cpp)
  list(APPEND HEADERS RendererWasmMedia.h
                      RendererWebCodecs.h)
endif()

if("gbm" IN_LIST CORE_PLATFORM_NAME_LC OR "wayland" IN_LIST CORE_PLATFORM_NAME_LC)
  if("gbm" IN_LIST CORE_PLATFORM_NAME_LC AND TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES RendererDRMPRIME.cpp
                        VideoLayerBridgeDRMPRIME.cpp)
    list(APPEND HEADERS RendererDRMPRIME.h
                        VideoLayerBridgeDRMPRIME.h)
  endif()

  if(TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES RendererDRMPRIMEGLES.cpp
                        RendererVideoProcessorGLES.cpp
                        DRMPRIMECaptureGLES.cpp
                        DRMPRIMEEGL.cpp)
    list(APPEND HEADERS RendererDRMPRIMEGLES.h
                        RendererVideoProcessorGLES.h
                        DRMPRIMECaptureGLES.h
                        DRMPRIMEEGL.h)
  endif()
endif()

if("webos" IN_LIST CORE_PLATFORM_NAME_LC)
  list(APPEND SOURCES RendererStarfish.cpp)
  list(APPEND HEADERS RendererStarfish.h)
endif()

# we might want to build on linux systems
# with ENABLE_VDPAU=OFF and ENABLE_VAAPI=OFF
if(SOURCES)
  core_add_library(videorenderers_hwdec)
endif()
