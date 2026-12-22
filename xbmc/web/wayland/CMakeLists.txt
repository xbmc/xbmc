if(HAS_WEB_BACKEND AND TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebBackendWayland.cpp)

  set(HEADERS WebBackendWayland.h)

  if(TARGET ${APP_NAME_LC}::OpenGLES)
    list(APPEND SOURCES WebVideoServer.cpp)
    list(APPEND HEADERS WebVideoServer.h
                        kodi-web-video.h)
  endif()

  core_add_library(web_wayland)
endif()
