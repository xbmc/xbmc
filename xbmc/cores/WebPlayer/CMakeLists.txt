if(HAS_WEB_BACKEND)
  set(SOURCES GUIDialogWebOSD.cpp
              GUIWindowFullScreenWeb.cpp
              WebPlayer.cpp
              WebPlayerViewOwner.cpp
              WebPlayerVisibility.cpp)

  set(HEADERS GUIDialogWebOSD.h
              GUIWindowFullScreenWeb.h
              WebPlayer.h
              WebPlayerDefs.h
              WebPlayerViewOwner.h
              WebPlayerVisibility.h)

  core_add_library(webplayer)

  if(ENABLE_TESTING)
    add_subdirectory(test)
  endif()
endif()
