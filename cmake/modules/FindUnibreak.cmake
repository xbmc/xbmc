# FindUnibreak
# ------------
# Defines ${APP_NAME_LC}::Unibreak for Unicode line and grapheme boundaries.

if(NOT TARGET ${APP_NAME_LC}::Unibreak)
  include(cmake/scripts/common/ModuleHelpers.cmake)

  set(Unibreak_MODULE_LC libunibreak)
  SETUP_BUILD_VARS()
  SETUP_FIND_SPECS()

  if(NOT ENABLE_INTERNAL_UNIBREAK OR NOT (KODI_DEPENDSBUILD OR WIN32 OR WINDOWS_STORE))
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
      pkg_check_modules(libunibreak QUIET IMPORTED_TARGET libunibreak${PC_Unibreak_FIND_SPEC})
    endif()
  endif()

  if(TARGET PkgConfig::libunibreak)
    add_library(${APP_NAME_LC}::Unibreak ALIAS PkgConfig::libunibreak)
  elseif(ENABLE_INTERNAL_UNIBREAK)
    set(PATCH_COMMAND ${CMAKE_COMMAND} -E copy
                      ${CORE_SOURCE_DIR}/tools/depends/target/libunibreak/CMakeLists.txt
                      <SOURCE_DIR>/CMakeLists.txt)
    set(CMAKE_ARGS -DCMAKE_POSITION_INDEPENDENT_CODE=ON)
    BUILD_DEP_TARGET()
    SETUP_BUILD_TARGET()
    add_dependencies(${APP_NAME_LC}::Unibreak ${LIBUNIBREAK_BUILD_NAME})
    ADD_MULTICONFIG_BUILDMACRO()
  elseif(Unibreak_FIND_REQUIRED)
    message(FATAL_ERROR "libunibreak was not found. Try -DENABLE_INTERNAL_UNIBREAK=ON")
  endif()
endif()
