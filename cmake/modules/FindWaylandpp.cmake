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
  endif()

  find_path(WAYLANDPP_INCLUDE_DIR wayland-client.hpp HINTS ${PC_WAYLANDPP_INCLUDEDIR})

  find_library(WAYLANDPP_CLIENT_LIBRARY NAMES wayland-client++
                                        HINTS ${PC_WAYLANDPP_LIBRARY_DIRS})

  find_library(WAYLANDPP_CURSOR_LIBRARY NAMES wayland-cursor++
                                        HINTS ${PC_WAYLANDPP_LIBRARY_DIRS})

  find_library(WAYLANDPP_EGL_LIBRARY NAMES wayland-egl++
                                     HINTS ${PC_WAYLANDPP_LIBRARY_DIRS})

  # Standalone builds of waylandpp can also provide static archives.
  # Their private C dependencies must then be linked by the consumer.
  if(KODI_DEPENDSBUILD OR WAYLANDPP_CLIENT_LIBRARY MATCHES "[.]a$"
                       OR WAYLANDPP_CURSOR_LIBRARY MATCHES "[.]a$"
                       OR WAYLANDPP_EGL_LIBRARY MATCHES "[.]a$")
    pkg_check_modules(PC_WAYLANDC wayland-client wayland-egl wayland-cursor ${SEARCH_QUIET})

    if(PREFER_TOOLCHAIN_PATH)
      set(WAYLAND_SEARCH_PATH ${PREFER_TOOLCHAIN_PATH}
                              NO_DEFAULT_PATH
                              PATH_SUFFIXES usr/lib)
    else()
      set(WAYLAND_SEARCH_PATH ${PC_WAYLANDC_LIBRARY_DIRS})
    endif()

    find_library(WAYLANDC_CLIENT_LIBRARY NAMES wayland-client
                                         HINTS ${WAYLAND_SEARCH_PATH}
                                         REQUIRED)
    find_library(WAYLANDC_CURSOR_LIBRARY NAMES wayland-cursor
                                         HINTS ${WAYLAND_SEARCH_PATH}
                                         REQUIRED)
    find_library(WAYLANDC_EGL_LIBRARY NAMES wayland-egl
                                      HINTS ${WAYLAND_SEARCH_PATH}
                                      REQUIRED)

    set(WAYLANDPP_STATIC_DEPS ${WAYLANDC_CLIENT_LIBRARY}
                              ${WAYLANDC_CURSOR_LIBRARY}
                              ${WAYLANDC_EGL_LIBRARY})
  endif()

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
                                    VERSION_VAR WAYLANDPP_wayland-client++_VERSION
                                    REASON_FAILURE_MESSAGE "${WAYLANDPP_REASON}")

  if(WAYLANDPP_FOUND)

    find_package(WaylandPPScanner REQUIRED ${SEARCH_QUIET})

    set(WAYLANDPP_INCLUDE_DIRS ${WAYLANDPP_INCLUDE_DIR})
    set(WAYLANDPP_LIBRARIES 
                            ${WAYLANDPP_STATIC_DEPS})

    if(WAYLANDPP_STATIC_DEPS)
      add_library(${APP_NAME_LC}::waylandc-egl UNKNOWN IMPORTED)
      set_target_properties(${APP_NAME_LC}::waylandc-egl PROPERTIES
                                                          IMPORTED_LOCATION "${WAYLANDC_EGL_LIBRARY}")

      add_library(${APP_NAME_LC}::waylandc-cursor UNKNOWN IMPORTED)
      set_target_properties(${APP_NAME_LC}::waylandc-cursor PROPERTIES
                                                             IMPORTED_LOCATION "${WAYLANDC_CURSOR_LIBRARY}")

      add_library(${APP_NAME_LC}::waylandc-client UNKNOWN IMPORTED)
      set_target_properties(${APP_NAME_LC}::waylandc-client PROPERTIES
                                                             IMPORTED_LOCATION "${WAYLANDC_CLIENT_LIBRARY}")
    endif()

    add_library(${APP_NAME_LC}::waylandpp-egl UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::waylandpp-egl PROPERTIES
                                                        IMPORTED_LOCATION "${WAYLANDPP_EGL_LIBRARY}"
                                                        INTERFACE_INCLUDE_DIRECTORIES "${WAYLANDPP_INCLUDE_DIR}")

    add_library(${APP_NAME_LC}::waylandpp-cursor UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::waylandpp-cursor PROPERTIES
                                                           IMPORTED_LOCATION "${WAYLANDPP_CURSOR_LIBRARY}"
                                                           INTERFACE_INCLUDE_DIRECTORIES "${WAYLANDPP_INCLUDE_DIR}")

    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                                                                     IMPORTED_LOCATION "${WAYLANDPP_CLIENT_LIBRARY}"
                                                                     INTERFACE_INCLUDE_DIRECTORIES "${WAYLANDPP_INCLUDE_DIR}"
                                                                     INTERFACE_COMPILE_DEFINITIONS HAVE_WAYLAND
                                                                     INTERFACE_LINK_LIBRARIES "${APP_NAME_LC}::waylandpp-cursor;${APP_NAME_LC}::waylandpp-egl;$<TARGET_NAME_IF_EXISTS:${APP_NAME_LC}::waylandc-egl>;$<TARGET_NAME_IF_EXISTS:${APP_NAME_LC}::waylandc-cursor>;$<TARGET_NAME_IF_EXISTS:${APP_NAME_LC}::waylandc-client>")

  endif()
endif()
