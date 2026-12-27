set(SOURCES AddonVideoCodec.cpp
            DVDVideoCodec.cpp
            DVDVideoCodecFFmpeg.cpp
            DVDVideoCodecWebCodecsBitstream.cpp)

set(HEADERS AddonVideoCodec.h
            DVDVideoCodec.h
            DVDVideoCodecFFmpeg.h
            DVDVideoCodecWebCodecsBitstream.h
            DVDVideoPP.h)

if(TARGET ffmpeg::libpostproc)
  list(APPEND SOURCES DVDVideoPPFFmpeg.cpp)
  list(APPEND HEADERS DVDVideoPPFFmpeg.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL windows OR CORE_SYSTEM_NAME STREQUAL windowsstore)
  list(APPEND SOURCES AddonVideoProcessor.cpp
                      DVDVideoCodecProcessor.cpp
                      DXVA.cpp
                      DXVAReadback.cpp)
  list(APPEND HEADERS AddonVideoProcessor.h
                      DVDVideoCodecProcessor.h
                      DXVA.h
                      DXVAReadback.h
                      VideoProcessorChain.h
                      VideoProcessorSchedule.h)
endif()

if(TARGET ${APP_NAME_LC}::VDPAU)
  list(APPEND SOURCES VDPAU.cpp)
  list(APPEND HEADERS VDPAU.h)
endif()

if(TARGET ${APP_NAME_LC}::VAAPI)
  list(APPEND SOURCES VAAPI.cpp)
  list(APPEND HEADERS VAAPI.h)
endif()

if(TARGET ${APP_NAME_LC}::NVDEC)
  list(APPEND SOURCES NVDEC.cpp)
  list(APPEND HEADERS NVDEC.h)
endif()

if(APPLE)
  list(APPEND SOURCES VTB.cpp)
  list(APPEND HEADERS VTB.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL android)
  list(APPEND SOURCES DVDVideoCodecAndroidMediaCodec.cpp)
  list(APPEND HEADERS DVDVideoCodecAndroidMediaCodec.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL wasm)
  list(APPEND SOURCES DVDVideoCodecWebCodecs.cpp)
  list(APPEND HEADERS DVDVideoCodecWebCodecs.h
                      DVDVideoCodecWebCodecsBridge.h)
endif()

if(("gbm" IN_LIST CORE_PLATFORM_NAME_LC OR "wayland" IN_LIST CORE_PLATFORM_NAME_LC) AND
   TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES AddonVideoProcessor.cpp
                      DVDVideoCodecDRMPRIME.cpp
                      DVDVideoCodecProcessor.cpp)
  list(APPEND HEADERS AddonVideoProcessor.h
                      DVDVideoCodecDRMPRIME.h
                      DVDVideoCodecProcessor.h
                      VideoProcessorChain.h
                      VideoProcessorSchedule.h)
endif()

core_add_library(dvdvideocodecs)
