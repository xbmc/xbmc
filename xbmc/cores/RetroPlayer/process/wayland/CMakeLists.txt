if(TARGET ${APP_NAME_LC}::EGL)
  set(SOURCES RPProcessInfoWaylandEGL.cpp)
  set(HEADERS RPProcessInfoWaylandEGL.h)

  core_add_library(rp-process-wayland)
endif()
