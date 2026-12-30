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

  # Search PREFER_TOOLCHAIN_PATH first only for the Wayland C libraries.
  # Other dependencies use the wrapper's metadata paths first: the webOS
  # toolchain's shared libffi.so.8 is unavailable on webOS 5 to 8.
  # GNU's -l:filename is literal.
  function(_waylandpp_find_library _name _prefix _exact _result)
    unset(_waylandpp_library CACHE)
    if(_exact)
      # Disable name decoration only in this function; retain library search paths.
      set(CMAKE_FIND_LIBRARY_PREFIXES "")
      set(CMAKE_FIND_LIBRARY_SUFFIXES "")
    endif()
    if(PREFER_TOOLCHAIN_PATH AND
       (_name MATCHES "^wayland-(client|cursor|egl)$" OR
        (_exact AND _name MATCHES "^libwayland-(client|cursor|egl)[.]a$")))
      find_library(_waylandpp_library NAMES "${_name}"
                   HINTS ${PREFER_TOOLCHAIN_PATH}
                   PATH_SUFFIXES usr/lib NO_DEFAULT_PATH)
    endif()
    find_library(_waylandpp_library NAMES "${_name}"
                 HINTS ${${_prefix}_LIBRARY_DIRS}
                 NO_DEFAULT_PATH)
    find_library(_waylandpp_library NAMES "${_name}" REQUIRED)
    if(_exact)
      get_filename_component(_filename "${_waylandpp_library}" NAME)
      if(NOT _filename STREQUAL _name)
        message(FATAL_ERROR "Could not resolve exact Waylandpp library filename ${_name}")
      endif()
    endif()
    set(${_result} "${_waylandpp_library}" PARENT_SCOPE)
    unset(_waylandpp_library CACHE)
  endfunction()

  # An exact archive filename or absolute archive path in public metadata
  # selects that wrapper, even when both shared and static variants exist.
  foreach(_component IN ITEMS EGL CURSOR CLIENT)
    string(TOLOWER "${_component}" _component_name)
    # A previous static query may have failed while the wrapper itself was found.
    unset(PC_WAYLANDPP_${_component}_FOUND CACHE)
    pkg_check_modules(PC_WAYLANDPP_${_component} wayland-${_component_name}++ ${SEARCH_QUIET})

    foreach(_flag IN LISTS PC_WAYLANDPP_${_component}_LDFLAGS)
      if(_flag MATCHES "^-l:(libwayland-${_component_name}[+][+][.]a)$")
        _waylandpp_find_library("${CMAKE_MATCH_1}" PC_WAYLANDPP_${_component} TRUE
                                WAYLANDPP_${_component}_LIBRARY)
        break()
      elseif(IS_ABSOLUTE "${_flag}")
        get_filename_component(_filename "${_flag}" NAME)
        if(_filename MATCHES "^libwayland-${_component_name}[+][+][.]a$")
          set(WAYLANDPP_${_component}_LIBRARY "${_flag}")
          break()
        endif()
      endif()
    endforeach()
  endforeach()

  # Select each component's pkg-config metadata according to its actual
  # library type. In mixed installations a shared wrapper should not pull in
  # private dependencies it does not need.
  set(WAYLANDPP_LIBRARIES)
  set(_waylandpp_include_dirs ${WAYLANDPP_INCLUDE_DIR})
  set(_waylandpp_compile_options)
  set(_waylandpp_link_options)
  foreach(_component IN ITEMS EGL CURSOR CLIENT)
    string(TOLOWER "${_component}" _component_name)
    set(_waylandpp_pc_prefix PC_WAYLANDPP_${_component})
    if(WAYLANDPP_${_component}_LIBRARY MATCHES "[.]a$")
      string(APPEND _waylandpp_pc_prefix "_STATIC")
    endif()

    if(NOT PC_WAYLANDPP_${_component}_FOUND)
      message(SEND_ERROR "Missing ${_waylandpp_pc_prefix} link metadata for wayland-${_component_name}++")
      return()
    endif()

    list(APPEND _waylandpp_include_dirs ${${_waylandpp_pc_prefix}_INCLUDE_DIRS})
    list(APPEND _waylandpp_compile_options ${${_waylandpp_pc_prefix}_CFLAGS_OTHER})

    # Read the ordered flags: pkg-config/CMake put absolute archive paths in
    # LDFLAGS_OTHER rather than LIBRARIES, but they must remain link libraries.
    set(_wrapper_found FALSE)
    foreach(_flag IN LISTS ${_waylandpp_pc_prefix}_LDFLAGS)
      if(_flag MATCHES "^-L")
        continue()
      elseif(_flag MATCHES "^-l:(.+[.]a)$")
        _waylandpp_find_library("${CMAKE_MATCH_1}" ${_waylandpp_pc_prefix} TRUE _library)
      elseif(_flag MATCHES "^-l:")
        # CMake may replace an exact shared-library pathname with a plain -l
        # item (e.g. a DSO without SONAME). Do not silently link another file.
        message(SEND_ERROR "Unsupported exact shared library name ${_flag} in ${_waylandpp_pc_prefix}")
        return()
      elseif(_flag MATCHES "^-l(.+)$")
        set(_name "${CMAKE_MATCH_1}")
        if(_name STREQUAL "wayland-client++")
          set(_library "${WAYLANDPP_CLIENT_LIBRARY}")
        elseif(_name STREQUAL "wayland-cursor++")
          set(_library "${WAYLANDPP_CURSOR_LIBRARY}")
        elseif(_name STREQUAL "wayland-egl++")
          set(_library "${WAYLANDPP_EGL_LIBRARY}")
        else()
          _waylandpp_find_library("${_name}" ${_waylandpp_pc_prefix} FALSE _library)
        endif()
      elseif(IS_ABSOLUTE "${_flag}" AND _flag MATCHES "[.]a$")
        if(NOT EXISTS "${_flag}")
          message(SEND_ERROR "Missing Waylandpp archive ${_flag}")
          return()
        endif()
        set(_library "${_flag}")
      else()
        list(APPEND _waylandpp_link_options "${_flag}")
        continue()
      endif()

      if(_library STREQUAL WAYLANDPP_${_component}_LIBRARY)
        set(_wrapper_found TRUE)
      endif()
      list(APPEND WAYLANDPP_LIBRARIES "${_library}")
    endforeach()
    if(NOT _wrapper_found)
      message(SEND_ERROR "Missing ${_waylandpp_pc_prefix} link metadata for wayland-${_component_name}++")
      return()
    endif()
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
