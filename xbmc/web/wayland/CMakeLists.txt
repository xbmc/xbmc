if(HAS_WEB_BACKEND AND TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebEngineTransportWayland.cpp)

  set(HEADERS WebEngineTransportWayland.h)

  core_add_library(web_wayland)
endif()
