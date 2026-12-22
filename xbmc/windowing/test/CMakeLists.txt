set(SOURCES TestGraphicContext.cpp
            TestResolution.cpp
            TestWinSystemPageLayer.cpp)

if(CORE_SYSTEM_NAME STREQUAL linux OR CORE_SYSTEM_NAME STREQUAL freebsd)
  list(APPEND SOURCES TestPageLayerComposed.cpp)
endif()

core_add_test_library(windowing_test)
