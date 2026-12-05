set(SOURCES AVPlayerDarwin.mm
            AVPlayerController.mm
            FairPlayConfig.cpp
            AVPlayerSubtitles.cpp
            FairPlayKeySession.mm)

set(HEADERS AVPlayerDarwin.h
            AVPlayerController.h
            FairPlayConfig.h
            AVPlayerSubtitles.h
            FairPlayKeySession.h)

if(CORE_SYSTEM_NAME STREQUAL osx)
  list(APPEND SOURCES AVPlayerView.mm)
  list(APPEND HEADERS AVPlayerView.h)
endif()

core_add_library(platform_darwin_avplayer)
