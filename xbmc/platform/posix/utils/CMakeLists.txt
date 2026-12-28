set(SOURCES Descriptors.cpp
            Mmap.cpp
            PosixInterfaceForCLog.cpp
            SharedMemory.cpp
            WebEngineProgramPosix.cpp)

set(HEADERS Descriptors.h
            FileHandle.h
            Mmap.h
            PosixInterfaceForCLog.h
            SharedMemory.h
            WebEngineProgramPosix.h)

core_add_library(platform_posix_utils)
