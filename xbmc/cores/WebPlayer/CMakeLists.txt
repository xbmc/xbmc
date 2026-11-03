if(TARGET ${APP_NAME_LC}::WaylandServer)
  set(SOURCES GUIDialogWebKeyboard.cpp
              GUIDialogWebOSD.cpp
              GUIWindowFullScreenWeb.cpp
              WebAudioSink.cpp
              WebClientManager.cpp
              WebFilterLists.cpp
              WebPlayer.cpp)

  set(HEADERS GUIDialogWebKeyboard.h
              GUIDialogWebOSD.h
              GUIWindowFullScreenWeb.h
              IWebHost.h
              WebApp.h
              WebAudioSink.h
              WebClientManager.h
              WebFilterLists.h
              WebPlayer.h
              WebPlayerDefs.h)

  core_add_library(webplayer)

  if(ENABLE_TESTING)
    add_subdirectory(test)
  endif()
endif()
