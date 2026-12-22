if(HAS_WEB_BACKEND AND TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebAudioServer.cpp
              WebEngineTransportWayland.cpp)

  set(HEADERS WebAudioServer.h
              WebEngineTransportWayland.h
              kodi-web-audio.h)

  if(TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES WebVideoServer.cpp)
    list(APPEND HEADERS WebVideoServer.h
                        kodi-web-video.h)
  endif()

  core_add_library(web_wayland)
endif()
