set(SOURCES AdapterAddresses.cpp
            NetworkWin32.cpp
            WSDiscoveryWin32.cpp)

set(HEADERS AdapterAddresses.h
            NetworkWin32.h
            WSDiscoveryWin32.h)

core_add_library(platform_win32_network)
