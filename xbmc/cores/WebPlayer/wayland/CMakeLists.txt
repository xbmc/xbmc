if(TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebAudioServer.cpp
              WebHostWayland.cpp
              WebVideoBuffer.cpp)

  set(HEADERS WebAudioServer.h
              WebHostWayland.h
              WebVideoBuffer.h
              kodi-web-audio.h)

  include_directories(${CMAKE_BINARY_DIR}/${CORE_BUILD_DIR}/platform/linux/waylandhost)

  core_add_library(webplayer_wayland)

  if(ENABLE_TESTING)
    add_subdirectory(test)
  endif()
endif()
