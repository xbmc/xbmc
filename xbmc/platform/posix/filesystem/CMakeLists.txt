set(SOURCES PosixDirectory.cpp
            PosixFile.cpp)

set(HEADERS PosixDirectory.h
            PosixFile.h)

if(TARGET ${APP_NAME_LC}::SmbClient)
  list(APPEND SOURCES SMBContextPool.cpp
                      SMBDirectory.cpp
                      SMBFile.cpp
                      SMBWSDiscovery.cpp
                      SMBWSDiscoveryListener.cpp
                      SMBWSDiscoveryUtils.cpp
                      SMBZeroconfServers.cpp)
  list(APPEND HEADERS SMBContextPool.h
                      SMBDirectory.h
                      SMBFile.h
                      SMBWSDiscovery.h
                      SMBWSDiscoveryListener.h
                      SMBWSDiscoveryUtils.h
                      SMBZeroconfServers.h)
endif()

# Android, tvOS and wasm provide their own
if(NOT CORE_SYSTEM_NAME STREQUAL android AND
   NOT CORE_SYSTEM_NAME STREQUAL wasm AND
   NOT CORE_PLATFORM_NAME_LC STREQUAL tvos)
  list(APPEND SOURCES PlatformFileSystemPosix.cpp)
endif()

core_add_library(platform_posix_filesystem)
