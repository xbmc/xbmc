#.rst:
# Findglm
# -------
# Finds the glm library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::glm - The glm INTERFACE library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  find_package(PkgConfig ${SEARCH_QUIET})
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(PC_GLM glm ${SEARCH_QUIET})
  endif()

  find_path(GLM_INCLUDE_DIR NAMES glm/glm.hpp
                            HINTS ${PC_GLM_INCLUDEDIR})

  if(NOT VERBOSE_FIND)
    set(${CMAKE_FIND_PACKAGE_NAME}_FIND_QUIETLY TRUE)
  endif()

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(glm
                                    REQUIRED_VARS GLM_INCLUDE_DIR
                                    VERSION_VAR PC_GLM_VERSION)

  if(GLM_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} INTERFACE IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                                                                     INTERFACE_INCLUDE_DIRECTORIES "${GLM_INCLUDE_DIR}")
  endif()

  mark_as_advanced(GLM_INCLUDE_DIR)
endif()
