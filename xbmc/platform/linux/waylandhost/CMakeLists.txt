if(TARGET ${APP_NAME_LC}::WaylandServer AND HAVE_LINUX_MEMFD)
  set(SOURCES WaylandHost.cpp)

  set(HEADERS WaylandHost.h)

  core_add_library(platform_linux_waylandhost)
endif()
