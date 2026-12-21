if(HAS_WEB_BACKEND AND TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebBackendWayland.cpp)

  set(HEADERS WebBackendWayland.h)

  core_add_library(web_wayland)
endif()
