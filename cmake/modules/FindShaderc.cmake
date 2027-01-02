#.rst:
# FindShaderc
# -----------
# Finds the shaderc library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::Shaderc - The shaderc IMPORTED library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  find_package(PkgConfig ${SEARCH_QUIET})
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(PC_SHADERC shaderc ${SEARCH_QUIET})
  endif()

  find_path(SHADERC_INCLUDE_DIR NAMES shaderc/shaderc.hpp
                                HINTS "$ENV{VULKAN_SDK}/include" ${PC_SHADERC_INCLUDEDIR})
  find_library(SHADERC_LIBRARY NAMES shaderc_shared shaderc shaderc_combined
                               HINTS "$ENV{VULKAN_SDK}/lib" ${PC_SHADERC_LIBDIR})

  set(SHADERC_VERSION ${PC_SHADERC_VERSION})

  if(NOT VERBOSE_FIND)
    set(${CMAKE_FIND_PACKAGE_NAME}_FIND_QUIETLY TRUE)
  endif()

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(Shaderc
                                    REQUIRED_VARS SHADERC_LIBRARY SHADERC_INCLUDE_DIR
                                    VERSION_VAR SHADERC_VERSION)

  if(SHADERC_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                                                                     IMPORTED_LOCATION "${SHADERC_LIBRARY}"
                                                                     INTERFACE_INCLUDE_DIRECTORIES "${SHADERC_INCLUDE_DIR}")
  endif()

  mark_as_advanced(SHADERC_INCLUDE_DIR SHADERC_LIBRARY)
endif()
