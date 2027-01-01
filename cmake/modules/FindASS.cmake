#.rst:
# FindASS
# -------
# Finds the ASS library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::ASS   - The ASS library
#

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})

  include(cmake/scripts/common/ModuleHelpers.cmake)

  macro(buildmacroASS)

    find_package(FreeType REQUIRED ${SEARCH_QUIET})
    find_package(HarfBuzz REQUIRED ${SEARCH_QUIET})
    find_package(FriBidi REQUIRED ${SEARCH_QUIET})
    find_package(Iconv REQUIRED ${SEARCH_QUIET})

    if(NOT (WIN32 OR WINDOWS_STORE))
      find_package(Fontconfig REQUIRED ${SEARCH_QUIET})
    endif()

    set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_VERSION ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_VER})

    if(WIN32 OR WINDOWS_STORE)
      find_package(Meson REQUIRED)
      find_package(Ninja REQUIRED)

      set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_SHARED_LIB TRUE)
      set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_libType shared)
      set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_DEBUG_POSTFIX d)

      set(patches "${CMAKE_SOURCE_DIR}/tools/depends/target/libass/01-win-remove-lib-version.patch"
                  "${CMAKE_SOURCE_DIR}/tools/depends/target/libass/02-win-dwrite-fontload.patch"
                  "${CMAKE_SOURCE_DIR}/tools/depends/target/libass/03-win-dwrite-prevent-ass_set_fonts_dir.patch"
                  "${CMAKE_SOURCE_DIR}/tools/depends/target/libass/04-win-nullcheck-shared_hdc.patch"
                  "${CMAKE_SOURCE_DIR}/tools/depends/target/libass/05-win-debug-postfix.patch")

      generate_patchcommand("${patches}")
      unset(patches)

      set(enable_asm disabled)
      if(SDK_TARGET_ARCH STREQUAL "x86" OR SDK_TARGET_ARCH STREQUAL "x64")
        find_package(NASM)
        if(NASM_EXECUTABLE)
          set(enable_asm enabled)
          set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC}_BINARIES "nasm" "NASM_EXECUTABLE")
        endif()
      endif()

      # iconv has no pkg-config file, so meson can only find it through the compiler search paths
      set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_C_FLAGS "-I${DEPENDS_PATH}/include")
      set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_EXE_LINKER_FLAGS "/LIBPATH:${DEPENDS_PATH}/lib")

      if(WINDOWS_STORE)
        # libass selects its UWP code paths based on the API family
        string(APPEND ${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_C_FLAGS " -DWINAPI_FAMILY=WINAPI_FAMILY_APP")
        string(APPEND ${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_EXE_LINKER_FLAGS " /APPCONTAINER windowsapp.lib")
      endif()

      create_module_dev_env()

      # generate meson cross file for build target
      generate_mesoncrossfile()

      # libass frees strings that Kodi allocates, so both must use the same C runtime
      set(CONFIGURE_COMMAND ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_dev_env}
                            ${CMAKE_COMMAND} -E env --modify NINJA=set:${NINJA_EXECUTABLE}
                            ${MESON_EXECUTABLE} setup ./build
                            --cmake-prefix-path=['${DEPENDS_PATH}/lib/cmake']
                            --buildtype=$<IF:$<CONFIG:Debug>,debug,release>
                            --default-library=${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_libType}
                            --prefix=${DEPENDS_PATH}
                            --libdir=lib
                            -Dasm=${enable_asm}
                            -Dcheckasm=disabled
                            -Dcompare=disabled
                            -Ddirectwrite=enabled
                            -Dfontconfig=disabled
                            -Dfuzz=disabled
                            -Dlibunibreak=disabled
                            -Dprofile=disabled
                            -Dtest=disabled
                            --cross-file=${DEPENDS_PATH}/share/${${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC}-cross-file.meson)

      set(BUILD_COMMAND ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_dev_env}
                        ${NINJA_EXECUTABLE} -C ./build)
      set(INSTALL_COMMAND ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_dev_env}
                          ${NINJA_EXECUTABLE} -C ./build install)
      set(BUILD_IN_SOURCE 1)
    else()
      find_program(AUTORECONF autoreconf REQUIRED)
      if (CMAKE_HOST_SYSTEM_NAME MATCHES "(Free|Net|Open)BSD")
        find_program(MAKE_EXECUTABLE gmake)
      endif()
      find_program(MAKE_EXECUTABLE make REQUIRED)

      if(ARCH MATCHES "^x86_64" OR ARCH STREQUAL x86-osx)
        find_package(NASM)
        if(NASM_EXECUTABLE)
          # libass configure hardcodes AS=nasm, which may not be in PATH at build time
          set(ASM_MAKE_ARGS "AS=${NASM_EXECUTABLE}")
        else()
          set(DISABLE_ASM "--disable-asm")
        endif()
      elseif(NOT ARCH MATCHES "^aarch64")
          set(DISABLE_ASM "--disable-asm")
      endif()

      set(CONFIGURE_COMMAND ${AUTORECONF} -vif
                    COMMAND ./configure
                              --prefix=${DEPENDS_PATH}
                              --disable-shared
                              --disable-libunibreak
                              --enable-fontconfig
                              ${DISABLE_ASM})

      set(BUILD_COMMAND ${MAKE_EXECUTABLE} ${ASM_MAKE_ARGS})
      set(INSTALL_COMMAND ${MAKE_EXECUTABLE} install)
      set(BUILD_IN_SOURCE 1)
    endif()

    BUILD_DEP_TARGET()

    # Link libraries for target interface
    set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_LINK_LIBRARIES ${APP_NAME_LC}::FriBidi ${APP_NAME_LC}::Iconv ${APP_NAME_LC}::HarfBuzz ${APP_NAME_LC}::FreeType)

    if(NOT (WIN32 OR WINDOWS_STORE))
      if(CMAKE_SYSTEM_NAME STREQUAL Darwin)
        # Coretext dependencies
        list(APPEND ${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_LINK_LIBRARIES "-framework CoreText"
                                                                        "-framework CoreFoundation")
      endif()

      list(APPEND ${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_LINK_LIBRARIES Fontconfig::Fontconfig)
      add_dependencies(${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_NAME} Fontconfig::Fontconfig)
    endif()

    # Add dependencies to build target
    add_dependencies(${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_NAME} ${APP_NAME_LC}::FriBidi
                                                                        ${APP_NAME_LC}::Iconv
                                                                        ${APP_NAME_LC}::HarfBuzz
                                                                        ${APP_NAME_LC}::FreeType)
  endmacro()

  set(${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC libass)

  SETUP_BUILD_VARS()

  SETUP_FIND_SPECS()

  SEARCH_EXISTING_PACKAGES()

  if(("${${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME}_VERSION}" VERSION_LESS ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_VER} AND ENABLE_INTERNAL_ASS) OR
    (((CORE_SYSTEM_NAME STREQUAL linux AND NOT "webos" IN_LIST CORE_PLATFORM_NAME_LC) OR CORE_SYSTEM_NAME STREQUAL freebsd) AND ENABLE_INTERNAL_ASS))
    message(STATUS "Building ${${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC}: \(version \"${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_VER}\"\)")
    cmake_language(EVAL CODE "
      buildmacro${CMAKE_FIND_PACKAGE_NAME}()
    ")

    # Meson installs a pkgconfig file. Remove the config of a legacy windows cmake build,
    # as otherwise it is always found first.
    if(TARGET libass::libass)
      file(REMOVE_RECURSE "${DEPENDS_PATH}/lib/cmake/libass")
    endif()
  endif()

  if(${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME}_FOUND)
    if(TARGET PkgConfig::${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME} AND NOT TARGET ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_NAME})
      add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ALIAS PkgConfig::${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME})

      if(WIN32 OR WINDOWS_STORE)
        # libass.pc only references the library of the last installed configuration
        set_target_properties(PkgConfig::${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME} PROPERTIES
                                                    INTERFACE_LINK_LIBRARIES "${DEPENDS_PATH}/lib/ass$<$<CONFIG:Debug>:d>.lib")
      endif()
    elseif(TARGET libass::libass AND NOT TARGET ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_NAME})
      # legacy target from the windows cmake build of libass
      add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ALIAS libass::libass)
    else()
      SETUP_BUILD_TARGET()
      add_dependencies(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_NAME})
    endif()

    ADD_MULTICONFIG_BUILDMACRO()
  else()
    if(ASS_FIND_REQUIRED)
      message(FATAL_ERROR "Ass libraries were not found.")
    endif()
  endif()
endif()
