if(TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES GUIWindowFullScreenWeb.cpp
              WebClientManager.cpp
              WebPlayer.cpp)

  set(HEADERS GUIWindowFullScreenWeb.h
              IWebHost.h
              WebApp.h
              WebClientManager.h
              WebPlayer.h
              WebPlayerDefs.h)

  core_add_library(webplayer)

  if(ENABLE_TESTING)
    add_subdirectory(test)
  endif()
endif()
