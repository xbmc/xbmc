if(TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES WebClientManager.cpp)

  set(HEADERS IWebHost.h
              WebApp.h
              WebClientManager.h)

  core_add_library(webplayer)
endif()
