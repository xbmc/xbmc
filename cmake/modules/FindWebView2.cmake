# FindWebView2
# ------------
# Finds the headers of the Microsoft Edge WebView2 SDK. Where the SDK is required
# (ENABLE_WEBVIEW2=ON) and the dependencies lack it, it puts the SDK's NuGet package into them
# first: its headers into include, WebView2Loader.dll into bin, which Kodi's DLLs come from
# (cmake/installdata/windows/dlls.txt). By default only an SDK already there is used.
#
# This will define the following target:
#
#   ${APP_NAME_LC}::WebView2 - The WebView2 SDK headers

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  include(cmake/scripts/common/ModuleHelpers.cmake)

  set(${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC webview2)

  SETUP_BUILD_VARS()

  if(ARCH STREQUAL win32)
    set(_webview2_runtime win-x86)
  else()
    set(_webview2_runtime win-${ARCH})
  endif()

  # The package is headers and a prebuilt DLL, so it is unpacked when CMake configures, before
  # the DLLs of the dependencies are collected
  if(WebView2_FIND_REQUIRED AND (NOT EXISTS ${DEPENDS_PATH}/include/WebView2.h OR
                                 NOT EXISTS ${DEPENDS_PATH}/bin/WebView2Loader.dll))
    set(_webview2_package ${TARBALL_DIR}/${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_ARCHIVE})
    set(_webview2_unpacked ${CMAKE_BINARY_DIR}/webview2)
    file(DOWNLOAD ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_FULL_URL} ${_webview2_package}
         EXPECTED_HASH ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_HASH}
         STATUS _webview2_status)
    list(GET _webview2_status 0 _webview2_error)
    if(_webview2_error EQUAL 0)
      file(ARCHIVE_EXTRACT INPUT ${_webview2_package} DESTINATION ${_webview2_unpacked}
           PATTERNS build/native/include/* runtimes/${_webview2_runtime}/native/*)
      file(GLOB _webview2_headers ${_webview2_unpacked}/build/native/include/*.h)
      file(COPY ${_webview2_headers} DESTINATION ${DEPENDS_PATH}/include)
      file(COPY ${_webview2_unpacked}/runtimes/${_webview2_runtime}/native/WebView2Loader.dll
           DESTINATION ${DEPENDS_PATH}/bin)
    endif()
    unset(_webview2_package)
    unset(_webview2_unpacked)
    unset(_webview2_status)
    unset(_webview2_error)
    unset(_webview2_headers)
  endif()
  unset(_webview2_runtime)

  find_path(WEBVIEW2_INCLUDE_DIR NAMES WebView2.h WebView2EnvironmentOptions.h
                                 HINTS ${DEPENDS_PATH}/include NO_CACHE)
  find_file(WEBVIEW2_LOADER NAMES WebView2Loader.dll HINTS ${DEPENDS_PATH}/bin NO_CACHE)

  # an SDK in the dependencies is the pinned one, the only one fetched
  if(WEBVIEW2_INCLUDE_DIR AND WEBVIEW2_LOADER)
    set(WEBVIEW2_VERSION ${WEBVIEW2_VER})
  endif()
  if(WebView2_FIND_REQUIRED)
    set(_webview2_reason "the WebView2 SDK ${WEBVIEW2_VER} could not be fetched")
  else()
    set(_webview2_reason "the dependencies hold no WebView2 SDK, -DENABLE_WEBVIEW2=ON fetches ${WEBVIEW2_VER}")
  endif()

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(WebView2
                                    REQUIRED_VARS WEBVIEW2_INCLUDE_DIR WEBVIEW2_LOADER
                                    VERSION_VAR WEBVIEW2_VERSION
                                    REASON_FAILURE_MESSAGE "${_webview2_reason}")
  unset(_webview2_reason)

  if(WEBVIEW2_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} INTERFACE IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                          INTERFACE_INCLUDE_DIRECTORIES "${WEBVIEW2_INCLUDE_DIR}")
  else()
    if(WebView2_FIND_REQUIRED)
      message(FATAL_ERROR "Could not find or fetch the WebView2 SDK ${WEBVIEW2_VER}")
    endif()
  endif()
endif()
