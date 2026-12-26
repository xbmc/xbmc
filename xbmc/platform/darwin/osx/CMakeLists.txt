set(SOURCES CocoaInterface.mm
            CPUInfoOsx.cpp
            GPUInfoMacOS.cpp
            HotKeyController.mm
            MediaKeys.mm
            PlatformDarwinOSX.mm
            WebBackendOSX.mm)

set(HEADERS CocoaInterface.h
            CPUInfoOsx.h
            GPUInfoMacOS.h
            HotKeyController.h
            MediaKeys.h
            PlatformDarwinOSX.h
            WebBackendOSX.h)

core_add_library(platform_osx)
