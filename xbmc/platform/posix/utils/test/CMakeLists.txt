set(SOURCES TestDescriptors.cpp)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND SOURCES TestWebProgram.cpp)
endif()

core_add_test_library(platform_posix_utils_test)
