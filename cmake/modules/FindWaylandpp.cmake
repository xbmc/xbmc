# FindWaylandpp
# -------------
# Finds the waylandpp library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::Waylandpp   - The waylandpp library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  find_package(PkgConfig ${SEARCH_QUIET})
  pkg_check_modules(PC_WAYLANDPP wayland-client++ wayland-egl++ wayland-cursor++ ${SEARCH_QUIET})

  if(PC_WAYLANDPP_FOUND)
    pkg_get_variable(PC_WAYLANDPP_PKGDATADIR wayland-client++ pkgdatadir)
  else()
    message(SEND_ERROR "wayland-client++ not found via pkg-config")
    return()
  endif()

  find_path(WAYLANDPP_INCLUDE_DIR wayland-client.hpp HINTS ${PC_WAYLANDPP_INCLUDEDIR})

  find_library(WAYLANDPP_CLIENT_LIBRARY NAMES wayland-client++
                                        HINTS ${PC_WAYLANDPP_LIBRARY_DIRS})

  find_library(WAYLANDPP_CURSOR_LIBRARY NAMES wayland-cursor++
                                        HINTS ${PC_WAYLANDPP_LIBRARY_DIRS})

  find_library(WAYLANDPP_EGL_LIBRARY NAMES wayland-egl++
                                     HINTS ${PC_WAYLANDPP_LIBRARY_DIRS})

  # Select each component's pkg-config metadata according to its actual
  # library type. In mixed installations a shared wrapper should not pull in
  # private dependencies it does not need.
  set(WAYLANDPP_LIBRARIES)
  set(_waylandpp_include_dirs ${WAYLANDPP_INCLUDE_DIR})
  set(_waylandpp_compile_options)
  set(_waylandpp_link_options)
  foreach(_component IN ITEMS EGL CURSOR CLIENT)
    string(TOLOWER "${_component}" _component_name)
    pkg_check_modules(PC_WAYLANDPP_${_component} wayland-${_component_name}++ ${SEARCH_QUIET})

    set(_waylandpp_pc_prefix PC_WAYLANDPP_${_component})
    if(WAYLANDPP_${_component}_LIBRARY MATCHES "[.]a$")
      string(APPEND _waylandpp_pc_prefix "_STATIC")
    endif()

    if(NOT PC_WAYLANDPP_${_component}_FOUND
       OR NOT "wayland-${_component_name}++" IN_LIST ${_waylandpp_pc_prefix}_LIBRARIES)
      message(SEND_ERROR "Missing ${_waylandpp_pc_prefix} link metadata for wayland-${_component_name}++")
      return()
    endif()

    list(APPEND _waylandpp_include_dirs ${${_waylandpp_pc_prefix}_INCLUDE_DIRS})
    list(APPEND _waylandpp_compile_options ${${_waylandpp_pc_prefix}_CFLAGS_OTHER})
    list(APPEND _waylandpp_link_options ${${_waylandpp_pc_prefix}_LDFLAGS_OTHER})

    # Keep the actual wrapper choices and the metadata's link order, including
    # repeated dependencies that may be needed when linking static archives.
    foreach(_library IN LISTS ${_waylandpp_pc_prefix}_LIBRARIES)
      if(_library STREQUAL "wayland-client++")
        list(APPEND WAYLANDPP_LIBRARIES "${WAYLANDPP_CLIENT_LIBRARY}")
      elseif(_library STREQUAL "wayland-cursor++")
        list(APPEND WAYLANDPP_LIBRARIES "${WAYLANDPP_CURSOR_LIBRARY}")
      elseif(_library STREQUAL "wayland-egl++")
        list(APPEND WAYLANDPP_LIBRARIES "${WAYLANDPP_EGL_LIBRARY}")
      else()
        unset(_waylandpp_library CACHE)
        if(PREFER_TOOLCHAIN_PATH)
          find_library(_waylandpp_library NAMES "${_library}"
                       HINTS ${PREFER_TOOLCHAIN_PATH}
                       PATH_SUFFIXES usr/lib NO_DEFAULT_PATH)
        endif()
        find_library(_waylandpp_library NAMES "${_library}"
                     HINTS ${${_waylandpp_pc_prefix}_LIBRARY_DIRS}
                     NO_DEFAULT_PATH)
        find_library(_waylandpp_library NAMES "${_library}" REQUIRED)
        list(APPEND WAYLANDPP_LIBRARIES "${_waylandpp_library}")
        unset(_waylandpp_library CACHE)
      endif()
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES _waylandpp_include_dirs)

  # Promote to cache variables so all code can access it
  set(WAYLANDPP_PROTOCOLS_DIR "${PC_WAYLANDPP_PKGDATADIR}/protocols" CACHE INTERNAL "")

  set(WAYLANDPP_PROTOCOLS_XMLS "${WAYLANDPP_PROTOCOLS_DIR}/presentation-time.xml"
                               "${WAYLANDPP_PROTOCOLS_DIR}/xdg-shell.xml")

  # pkg-config finding the package is not evidence the descriptions were installed with it
  foreach(xml IN LISTS WAYLANDPP_PROTOCOLS_XMLS)
    if(NOT EXISTS "${xml}")
      list(APPEND _missing_xmls "${xml}")
    endif()
  endforeach()

  if(_missing_xmls)
    list(JOIN _missing_xmls "\n    " _missing_xmls)
    set(WAYLANDPP_REASON "waylandpp was found via pkg-config, but these protocol descriptions are not installed:\n    ${_missing_xmls}")
    unset(WAYLANDPP_PROTOCOLS_XMLS)
    unset(_missing_xmls)
  endif()

  set(WAYLANDPP_PROTOCOLS_XMLS ${WAYLANDPP_PROTOCOLS_XMLS} CACHE INTERNAL "")

  if(NOT VERBOSE_FIND)
     set(${CMAKE_FIND_PACKAGE_NAME}_FIND_QUIETLY TRUE)
   endif()

  include (FindPackageHandleStandardArgs)
  find_package_handle_standard_args(Waylandpp
                                    REQUIRED_VARS WAYLANDPP_INCLUDE_DIR
                                                  WAYLANDPP_CLIENT_LIBRARY
                                                  WAYLANDPP_CURSOR_LIBRARY
                                                  WAYLANDPP_EGL_LIBRARY
                                                  WAYLANDPP_PROTOCOLS_XMLS
                                    VERSION_VAR PC_WAYLANDPP_CLIENT_VERSION
                                    REASON_FAILURE_MESSAGE "${WAYLANDPP_REASON}")

  if(WAYLANDPP_FOUND)

    find_package(WaylandPPScanner REQUIRED ${SEARCH_QUIET})

    set(WAYLANDPP_INCLUDE_DIRS ${WAYLANDPP_INCLUDE_DIR})
    add_library(${APP_NAME_LC}::waylandpp-egl UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::waylandpp-egl PROPERTIES
                                                        IMPORTED_LOCATION "${WAYLANDPP_EGL_LIBRARY}"
                                                        INTERFACE_INCLUDE_DIRECTORIES "${WAYLANDPP_INCLUDE_DIR}")

    add_library(${APP_NAME_LC}::waylandpp-cursor UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::waylandpp-cursor PROPERTIES
                                                           IMPORTED_LOCATION "${WAYLANDPP_CURSOR_LIBRARY}"
                                                           INTERFACE_INCLUDE_DIRECTORIES "${WAYLANDPP_INCLUDE_DIR}")

    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} INTERFACE IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                          INTERFACE_INCLUDE_DIRECTORIES "${_waylandpp_include_dirs}"
                          INTERFACE_COMPILE_OPTIONS "${_waylandpp_compile_options}"
                          INTERFACE_COMPILE_DEFINITIONS HAVE_WAYLAND
                          INTERFACE_LINK_LIBRARIES "${WAYLANDPP_LIBRARIES}"
                          INTERFACE_LINK_OPTIONS "${_waylandpp_link_options}")

  endif()
endif()
