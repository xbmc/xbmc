#.rst:
# FindVulkan
# ----------
# Finds the Vulkan library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::Vulkan - The Vulkan IMPORTED library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  find_package(PkgConfig ${SEARCH_QUIET})
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(PC_VULKAN vulkan>=1.3.239 ${SEARCH_QUIET})
  endif()

  find_path(VULKAN_INCLUDE_DIR NAMES vulkan/vulkan.hpp
                               HINTS "$ENV{VULKAN_SDK}/include" ${PC_VULKAN_INCLUDEDIR})
  find_library(VULKAN_LIBRARY NAMES vulkan
                              HINTS "$ENV{VULKAN_SDK}/lib" ${PC_VULKAN_LIBDIR})

  set(VULKAN_VERSION ${PC_VULKAN_VERSION})

  if(NOT VERBOSE_FIND)
    set(${CMAKE_FIND_PACKAGE_NAME}_FIND_QUIETLY TRUE)
  endif()

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(Vulkan
                                    REQUIRED_VARS VULKAN_LIBRARY VULKAN_INCLUDE_DIR
                                    VERSION_VAR VULKAN_VERSION)

  if(VULKAN_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                                                                     IMPORTED_LOCATION "${VULKAN_LIBRARY}"
                                                                     INTERFACE_INCLUDE_DIRECTORIES "${VULKAN_INCLUDE_DIR}"
                                                                     INTERFACE_COMPILE_DEFINITIONS HAS_VULKAN=1)
  endif()

  mark_as_advanced(VULKAN_INCLUDE_DIR VULKAN_LIBRARY)
endif()
