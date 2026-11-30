set(SOURCES AnnouncementEvents.cpp
            AnnouncementManager.cpp
            AnnouncementV14.cpp
            PlaybackValues.cpp)

set(HEADERS AnnouncementEvents.h
            AnnouncementManager.h
            AnnouncementMessages.h
            AnnouncementV14.h
            IAnnouncer.h
            PlaybackValues.h)

core_add_library(interfaces)
