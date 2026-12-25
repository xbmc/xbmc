set(SOURCES CocoaDPMSSupport.cpp
            OSScreenSaverOSX.cpp
            PageLayerOSX.mm
            VideoSyncOsx.mm
            WinEventsOSX.mm
            WinEventsOSXImpl.mm
            WinSystemOSX.mm)
set(HEADERS CocoaDPMSSupport.h
            OSScreenSaverOSX.h
            PageLayerOSX.h
            WinEventsOSX.h
            WinEventsOSXImpl.h
            VideoSyncOsx.h
            WinSystemOSX.h)

core_add_library(windowing_osx)
