set(SOURCES KernelNetwork.cpp
            NetworkPosix.cpp)

set(HEADERS KernelNetwork.h
            NetworkPosix.h)

core_add_library(platform_posix_network)
