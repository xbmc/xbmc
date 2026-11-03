if(TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebHostWayland.cpp
              WebVideoBuffer.cpp)

  set(HEADERS WebHostWayland.h
              WebVideoBuffer.h)

  include_directories(${CMAKE_BINARY_DIR}/${CORE_BUILD_DIR}/platform/linux/waylandhost)

  core_add_library(webplayer_wayland)

  if(ENABLE_TESTING)
    add_subdirectory(test)
  endif()
endif()
