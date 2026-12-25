if(HAS_WEB_BACKEND)
  set(SOURCES GUIDialogWebKeyboard.cpp
              GUIDialogWebOSD.cpp
              GUIWindowFullScreenWeb.cpp
              WebPlayer.cpp
              WebPlayerKeyboard.cpp
              WebPlayerMedia.cpp
              WebPlayerViewOwner.cpp
              WebPlayerVisibility.cpp)

  set(HEADERS GUIDialogWebKeyboard.h
              GUIDialogWebOSD.h
              GUIWindowFullScreenWeb.h
              WebPlayer.h
              WebPlayerDefs.h
              WebPlayerKeyboard.h
              WebPlayerMedia.h
              WebPlayerViewOwner.h
              WebPlayerVisibility.h)

  core_add_library(webplayer)

  if(ENABLE_TESTING)
    add_subdirectory(test)
  endif()
endif()
