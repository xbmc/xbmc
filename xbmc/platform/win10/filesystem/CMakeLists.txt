set(SOURCES PlatformFileSystemWin10.cpp
            WinLibraryDirectory.cpp
            WinLibraryFile.cpp)

set(HEADERS WinLibraryDirectory.h
            WinLibraryFile.h)

core_add_library(platform_win10_filesystem)
