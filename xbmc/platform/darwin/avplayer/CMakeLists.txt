set(SOURCES AVPlayerDarwin.mm
            FairPlayConfig.cpp
            FairPlayKeySession.mm)

set(HEADERS AVPlayerDarwin.h
            FairPlayConfig.h
            FairPlayKeySession.h)

core_add_library(platform_darwin_avplayer)
