set(SOURCES PosixDirectory.cpp
            PosixFile.cpp)

set(HEADERS PosixDirectory.h
            PosixFile.h)

if(TARGET ${APP_NAME_LC}::SmbClient)
  list(APPEND SOURCES SMBContextPool.cpp
                      SMBDirectory.cpp
                      SMBFile.cpp
                      SMBWSDiscovery.cpp
                      SMBWSDiscoveryListener.cpp)
  list(APPEND HEADERS SMBContextPool.h
                      SMBDirectory.h
                      SMBFile.h
                      SMBWSDiscovery.h
                      SMBWSDiscoveryListener.h)
endif()

core_add_library(platform_posix_filesystem)
