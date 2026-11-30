set(SOURCES AVPlayerDarwin.mm
            FairPlayConfig.cpp
            AVPlayerSubtitles.cpp
            FairPlayKeySession.mm)

set(HEADERS AVPlayerDarwin.h
            FairPlayConfig.h
            AVPlayerSubtitles.h
            FairPlayKeySession.h)

core_add_library(platform_darwin_avplayer)
