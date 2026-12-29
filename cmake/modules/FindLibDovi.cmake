# FindLibDovi
# -------
# Finds the libdovi library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::LibDovi   - The libDovi library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})

  include(cmake/scripts/common/ModuleHelpers.cmake)

  set(${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC libdovi)
  set(${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME dovi)
  set(${CMAKE_FIND_PACKAGE_NAME}_SEARCH_PATH_SUFFIXES libdovi)
  set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC}_DISABLE_VERSION ON)

  SETUP_BUILD_VARS()

  SETUP_FIND_SPECS()

  SEARCH_EXISTING_PACKAGES()

  if(${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME}_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ALIAS PkgConfig::PC_${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME})

    set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_COMPILE_DEFINITIONS HAVE_LIBDOVI)
    ADD_TARGET_COMPILE_DEFINITION()
  endif()
endif()
