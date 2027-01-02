#.rst:
# FindTracy
# ---------
# Builds the client library of the Tracy profiler from TRACY_SOURCE_DIR
#
# This will define the following target:
#
#   ${APP_NAME_LC}::Tracy - The Tracy client library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  set(TRACY_SOURCE_DIR "" CACHE PATH "Path to the source code of Tracy")

  include(FindPackageHandleStandardArgs)
  find_path(TRACY_INCLUDE_DIR tracy/Tracy.hpp HINTS ${TRACY_SOURCE_DIR}/public NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
  find_package_handle_standard_args(Tracy REQUIRED_VARS TRACY_SOURCE_DIR TRACY_INCLUDE_DIR)

  if(TRACY_FOUND)
    set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
    # Without this the client keeps everything in memory until a profiler connects.
    set(TRACY_ON_DEMAND ON CACHE BOOL "On-demand profiling")
    add_subdirectory(${TRACY_SOURCE_DIR} ${CMAKE_BINARY_DIR}/${CORE_BUILD_DIR}/tracy EXCLUDE_FROM_ALL)

    target_compile_definitions(TracyClient INTERFACE HAS_TRACY)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ALIAS TracyClient)
  endif()
endif()
