include(${CORE_SOURCE_DIR}/cmake/scripts/common/CheckTargetPlatform.cmake)

# handle addon depends
function(add_addon_depends addon searchpath)
  # input: string addon string searchpath

  set(OUTPUT_DIR ${ADDON_DEPENDS_PATH})
  # look for platform-specific dependencies
  file(GLOB_RECURSE cmake_input_files ${searchpath}/${CORE_SYSTEM_NAME}/*.txt)
  # backward compatibility
  if(NOT cmake_input_files AND CORE_SYSTEM_NAME STREQUAL windowsstore)
    file(GLOB_RECURSE cmake_input_files ${searchpath}/windows/*.txt)
  endif()
  file(GLOB_RECURSE cmake_input_files2 ${searchpath}/common/*.txt)
  list(APPEND cmake_input_files ${cmake_input_files2})

  foreach(file ${cmake_input_files})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${file})
    if(NOT (file MATCHES CMakeLists.txt OR
            file MATCHES install.txt OR
            file MATCHES noinstall.txt OR
            file MATCHES "flags.*[.]txt" OR
            file MATCHES deps.txt OR
            file MATCHES "[a-z]+-deps[.]txt" OR
            file MATCHES platforms.txt))
      message(STATUS "Processing ${file}")
      file(STRINGS ${file} def)
      string(REPLACE " " ";" def ${def})
      list(LENGTH def deflength)
      get_filename_component(dir ${file} DIRECTORY)

      # get the id of the dependency
      if(NOT "${def}" STREQUAL "")
        # read the id from the file
        list(GET def 0 id)
      else()
        # read the id from the filename
        get_filename_component(id ${file} NAME_WE)
      endif()

      # provided by Kodi on this platform (see the add-on toolchain); the
      # empty target satisfies the depends that list it as a dependency
      if(id IN_LIST ADDON_DEPENDS_PROVIDED)
        if(NOT TARGET ${id})
          add_custom_target(${id})
        endif()
        continue()
      endif()

      # check if the dependency has a platforms.txt
      set(platform_found FALSE)
      check_target_platform(${dir} ${CORE_SYSTEM_NAME} platform_found)

      if(${platform_found} AND NOT TARGET ${id})
        # determine the download URL of the dependency
        set(url "")
        if(deflength GREATER 1)
          list(GET def 1 url)
          message(STATUS "${id} url: ${url}")
        endif()

        # check if there are any library specific flags that need to be passed on
        if(EXISTS ${dir}/flags.txt)
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${dir}/flags.txt)
          file(STRINGS ${dir}/flags.txt extraflags)
          string(REPLACE " " ";" extraflags ${extraflags})

          message(STATUS "${id} extraflags: ${extraflags}")
        endif()

        if(EXISTS ${dir}/flags-${CPU}.txt)
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${dir}/flags-${CPU}.txt)
          file(STRINGS ${dir}/flags-${CPU}.txt archextraflags)
          string(REPLACE " " ";" archextraflags ${archextraflags})

          message(STATUS "${id} ${CPU} extraflags: ${archextraflags}")
          list(APPEND extraflags ${archextraflags})
        endif()

        set(BUILD_ARGS -DCMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}
                       -DOUTPUT_DIR=${OUTPUT_DIR}
                       -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
                       -DCMAKE_USER_MAKE_RULES_OVERRIDE=${CMAKE_USER_MAKE_RULES_OVERRIDE}
                       -DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX=${CMAKE_USER_MAKE_RULES_OVERRIDE_CXX}
                       -DCMAKE_INSTALL_PREFIX=${OUTPUT_DIR}
                       -DCORE_SYSTEM_NAME=${CORE_SYSTEM_NAME}
                       -DENABLE_STATIC=1
                       -DBUILD_SHARED_LIBS=0
                       ${ADDON_CCACHE_ARGS})
        # windows args
        if (CMAKE_SYSTEM_NAME STREQUAL WindowsStore OR CMAKE_SYSTEM_NAME STREQUAL Windows)
          list(APPEND BUILD_ARGS -DCMAKE_SYSTEM_NAME=${CMAKE_SYSTEM_NAME})
          if(ADDON_SYSTEM_PROCESSOR AND NOT CMAKE_TOOLCHAIN_FILE)
            list(APPEND BUILD_ARGS -DCMAKE_SYSTEM_PROCESSOR=${ADDON_SYSTEM_PROCESSOR})
          endif()
          list(APPEND BUILD_ARGS -DCMAKE_SYSTEM_VERSION=${CMAKE_SYSTEM_VERSION})
        endif()
        # if there are no make rules override files available take care of manually passing on ARCH_DEFINES
        if(NOT CMAKE_USER_MAKE_RULES_OVERRIDE AND NOT CMAKE_USER_MAKE_RULES_OVERRIDE_CXX)
          # make sure we create strings, not lists
          set(TMP_C_FLAGS "${CMAKE_C_FLAGS} ${ARCH_DEFINES}")
          set(TMP_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${ARCH_DEFINES}")
          if(MSVC)
            set(TMP_EXE_LINKER_FLAGS "/LIBPATH:${OUTPUT_DIR}/lib ${CMAKE_EXE_LINKER_FLAGS}")
          else()
            set(TMP_EXE_LINKER_FLAGS "-L${OUTPUT_DIR}/lib ${CMAKE_EXE_LINKER_FLAGS}")
          endif()
          if(MSVC AND CMAKE_SYSTEM_NAME STREQUAL WindowsStore)
            string(APPEND TMP_C_FLAGS " /wd4146 /wd4996")
          endif()
          list(APPEND BUILD_ARGS -DCMAKE_C_FLAGS=${TMP_C_FLAGS}
                                 -DCMAKE_CXX_FLAGS=${TMP_CXX_FLAGS}
                                 -DCMAKE_EXE_LINKER_FLAGS=${TMP_EXE_LINKER_FLAGS})
        endif()

        if(CMAKE_TOOLCHAIN_FILE)
          list(APPEND BUILD_ARGS -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE})
          message("toolchain specified")
          message(${BUILD_ARGS})
        endif()

        if(ADDON_EXTRA_ARGS)
          string(REPLACE " " ";" ADDON_EXTRA_ARGS ${ADDON_EXTRA_ARGS})
          list(APPEND BUILD_ARGS ${ADDON_EXTRA_ARGS})
          message("Addon Extra Args: ${ADDON_EXTRA_ARGS}")
        endif()

        # used for addons where need special folders to store there content (if
        # not set the addon define it byself).
        # e.g. Google Chromium addon where his git bring:
        # - "unable to create file" ... "Filename too long"
        # see also WARNING by Windows on: https://bitbucket.org/chromiumembedded/cef/wiki/MasterBuildQuickStart
        if(THIRD_PARTY_PATH)
          message(STATUS "Third party lib path specified")
          message(STATUS ${THIRD_PARTY_PATH})
          list(APPEND BUILD_ARGS -DTHIRD_PARTY_PATH=${THIRD_PARTY_PATH})
        endif()

        set(PATCH_COMMAND)

        # if there's a CMakeLists.txt use it to prepare the build
        if(EXISTS ${dir}/CMakeLists.txt)
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${dir}/CMakeLists.txt)
          list(APPEND PATCH_COMMAND COMMAND ${CMAKE_COMMAND} -E copy_if_different ${dir}/CMakeLists.txt ${BUILD_DIR}/${id}/src/${id})
        endif()

        # check if we have patches to apply
        file(GLOB patches ${dir}/*.patch)
        list(SORT patches)
        foreach(patch ${patches})
          set(patch_program ${PATCH_PROGRAM})
          if(NOT PATCH_PROGRAM OR "${PATCH_PROGRAM}" STREQUAL "")
            if(NOT PATCH_EXECUTABLE)
              # find the path to the patch executable

              if(WIN32)
                # On Windows prioritize Git patch.exe
                find_package(Git)
                if(Git_FOUND)
                  get_filename_component(GIT_DIR ${GIT_EXECUTABLE} DIRECTORY)
                  get_filename_component(GIT_DIR ${GIT_DIR} DIRECTORY)
                endif()
                find_program(PATCH_EXECUTABLE NAMES patch.exe HINTS ${GIT_DIR} PATH_SUFFIXES usr/bin)
              else()
                find_program(PATCH_EXECUTABLE NAMES patch)
              endif()
              if(NOT PATCH_EXECUTABLE)
                message(FATAL_ERROR "Missing patch command (we looked in ${CMAKE_PREFIX_PATH})")
              endif()
            endif()

            set(patch_program ${PATCH_EXECUTABLE})

            # On Windows "patch.exe" converts line endings unless --binary is
            # used. Do not use --binary for CRLF-only patches, such as patches
            # checked out with core.autocrlf=true.
            if(WIN32)
              file(READ ${patch} patch_content_hex HEX)
              # Split into exact bytes before looking for bare LF characters.
              string(REGEX MATCHALL ".." patch_content_bytes "${patch_content_hex}")
              set(previous_patch_byte "")
              foreach(patch_byte IN LISTS patch_content_bytes)
                # Force handling if any LF-only line endings remain
                if("${patch_byte}" STREQUAL "0a" AND NOT "${previous_patch_byte}" STREQUAL "0d")
                  list(APPEND patch_program --binary)
                  break()
                endif()
                set(previous_patch_byte "${patch_byte}")
              endforeach()
            endif()
          endif()

          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${patch})
          list(APPEND PATCH_COMMAND COMMAND ${patch_program} -p1 -i ${patch})
        endforeach()


        # if there's an install.txt use it to properly install the built files
        set(INSTALL_COMMAND "")
        if(EXISTS ${dir}/install.txt)
          set(INSTALL_COMMAND INSTALL_COMMAND ${CMAKE_COMMAND}
                                              -DINPUTDIR=${BUILD_DIR}/${id}/src/${id}-build/
                                              -DINPUTFILE=${dir}/install.txt
                                              -DDESTDIR=${OUTPUT_DIR}
                                              -DENABLE_STATIC=1
                                              "${extraflags}"
                                              -P ${PROJECT_SOURCE_DIR}/install.cmake)
        elseif(EXISTS ${dir}/noinstall.txt)
          set(INSTALL_COMMAND INSTALL_COMMAND "")
        endif()

        # check if there's a platform-specific or generic deps.txt containing dependencies on other libraries
        if(EXISTS ${dir}/${CORE_SYSTEM_NAME}-deps.txt)
          file(STRINGS ${dir}/${CORE_SYSTEM_NAME}-deps.txt deps)
          message(STATUS "${id} depends: ${deps}")
        # backward compatibility
        elseif(CORE_SYSTEM_NAME STREQUAL windowsstore AND EXISTS ${dir}/windows-deps.txt)
          file(STRINGS ${dir}/windows-deps.txt deps)
          message(STATUS "${id} depends: ${deps}")
        elseif(EXISTS ${dir}/deps.txt)
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${dir}/deps.txt)
          file(STRINGS ${dir}/deps.txt deps)
          message(STATUS "${id} depends: ${deps}")
        else()
          set(deps)
        endif()

        if (EXISTS "${dir}/${CORE_PLATFORM_NAME}-deps.txt" AND NOT "${CORE_PLATFORM_NAME}" STREQUAL "${CORE_SYSTEM_NAME}")
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/${CORE_PLATFORM_NAME}-deps.txt")
          file(STRINGS "${dir}/${CORE_PLATFORM_NAME}-deps.txt" platform_deps)
          message(STATUS "${id} platform-specific depends: ${platform_deps}")
          list(APPEND deps ${platform_deps})
        endif()

        if(CROSS_AUTOCONF AND AUTOCONF_FILES)
          foreach(afile ${AUTOCONF_FILES})
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${afile})
            list(APPEND PATCH_COMMAND COMMAND ${CMAKE_COMMAND} -E echo "AUTOCONF: copying ${afile} to ${BUILD_DIR}/${id}/src/${id}")
            list(APPEND PATCH_COMMAND COMMAND ${CMAKE_COMMAND} -E copy_if_different ${afile} ${BUILD_DIR}/${id}/src/${id})
          endforeach()
        endif()

        # prepare the setup of the call to externalproject_add()
        set(EXTERNALPROJECT_SETUP PREFIX ${BUILD_DIR}/${id}
                                  CMAKE_ARGS ${extraflags} ${BUILD_ARGS}
                                  PATCH_COMMAND ${PATCH_COMMAND}
                                  ${INSTALL_COMMAND})

        if(CMAKE_VERSION VERSION_GREATER 3.5.9)
          list(APPEND EXTERNALPROJECT_SETUP GIT_SHALLOW 1)
        endif()

        # if there's an url defined we need to pass that to externalproject_add()
        if(DEFINED url AND NOT "${url}" STREQUAL "")
          # check if there's a third parameter in the file
          if(deflength GREATER 2)
            # the third parameter is considered as a revision of a git repository
            list(GET def 2 revision)

            # CMake's own submodule update ignores GIT_SHALLOW and fetches each
            # submodule's whole history, so do it here with --depth 1
            cmake_policy(PUSH)
            if(POLICY CMP0097)
              cmake_policy(SET CMP0097 NEW)
            endif()
            externalproject_add(${id}
                                GIT_REPOSITORY ${url}
                                GIT_TAG ${revision}
                                GIT_SUBMODULES ""
                                ${EXTERNALPROJECT_SETUP})
            cmake_policy(POP)
            set(submodules_independent)
            if(POLICY CMP0114)
              set(submodules_independent INDEPENDENT TRUE)
            endif()
            # Disconnected updates leave update out of the build, and from
            # CMake 3.27 swap update and patch for update_disconnected and
            # patch_disconnected
            get_property(update_disconnected DIRECTORY PROPERTY EP_UPDATE_DISCONNECTED)
            if(NOT update_disconnected)
              set(submodules_after update)
              set(submodules_before patch)
            elseif(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
              set(submodules_after update_disconnected)
              set(submodules_before patch_disconnected)
            else()
              set(submodules_after download)
              set(submodules_before patch)
            endif()
            # Submodules don't inherit the clone's TLS settings, so pass them
            # on as ExternalProject does for its own submodule update
            set(tls_verify "${CMAKE_TLS_VERIFY}")
            if(tls_verify STREQUAL "")
              set(tls_verify "$ENV{CMAKE_TLS_VERIFY}")
            endif()
            set(tls_version "${CMAKE_TLS_VERSION}")
            if(tls_version STREQUAL "")
              set(tls_version "$ENV{CMAKE_TLS_VERSION}")
            endif()
            set(submodules_git_options)
            if(NOT tls_version STREQUAL "")
              list(APPEND submodules_git_options -c http.sslVersion=tlsv${tls_version})
            endif()
            if(NOT tls_verify STREQUAL "")
              if(tls_verify)
                list(APPEND submodules_git_options -c http.sslVerify=true)
              else()
                list(APPEND submodules_git_options -c http.sslVerify=false)
              endif()
            endif()
            set(record_revision)
            if(WIN32 AND ADDON_DEPENDS_CACHE)
              string(LENGTH "${revision}" revision_length)
              if(NOT revision_length EQUAL 40 OR NOT revision MATCHES "^[0-9a-fA-F]+$")
                # Record the actual checkout since a ref can move between configure and build.
                set(refs_dir "${OUTPUT_DIR}/.build-refs")
                file(APPEND "${refs_dir}/recipes" "${id} ${url} ${revision}\n")
                set(record_revision COMMAND "${GIT_EXECUTABLE}" log -1 --format=%H "--output=${refs_dir}/${id}" HEAD)
              endif()
            endif()
            externalproject_add_step(${id} submodules
                                     COMMAND "${GIT_EXECUTABLE}" ${submodules_git_options} submodule update --init --recursive --depth 1
                                     ${record_revision}
                                     COMMENT "Performing submodules step for '${id}'"
                                     DEPENDEES ${submodules_after}
                                     DEPENDERS ${submodules_before}
                                     ${submodules_independent}
                                     WORKING_DIRECTORY <SOURCE_DIR>)

            # For patchfiles to work, disable (users globally set) autocrlf=true
            if(CMAKE_MINIMUM_REQUIRED_VERSION VERSION_GREATER 3.7)
              message(AUTHOR_WARNING "Make use of GIT_CONFIG")
            endif()
            if(WIN32 AND patches)
              externalproject_add_step(${id} gitconfig
                                       COMMAND git config core.autocrlf false
                                       COMMAND git rm -rf --cached .
                                       COMMAND git reset --hard HEAD
                                       COMMENT "Performing gitconfig step: Disabling autocrlf to enable patching for '${id}'"
                                       DEPENDERS patch
                                       WORKING_DIRECTORY <SOURCE_DIR>)
            endif()
          else()
            set(CONFIGURE_COMMAND "")
            if(NOT WIN32)
              # manually specify the configure command to be able to pass in the custom PKG_CONFIG_PATH
              set(CONFIGURE_COMMAND PKG_CONFIG_PATH=${OUTPUT_DIR}/lib/pkgconfig
                                    ${CMAKE_COMMAND} -DCMAKE_LIBRARY_PATH=${OUTPUT_DIR}/lib ${extraflags} ${BUILD_ARGS}
                                    ${BUILD_DIR}/${id}/src/${id}
                                    -DPACKAGE_CONFIG_PATH=${OUTPUT_DIR}/lib/pkgconfig
                                    -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
                                    -DOUTPUT_DIR=${OUTPUT_DIR}
                                    -DCMAKE_PREFIX_PATH=${OUTPUT_DIR}
                                    -DCMAKE_INSTALL_PREFIX=${OUTPUT_DIR}
                                    -DCMAKE_INCLUDE_PATH=${OUTPUT_DIR}/include)
            endif()

            set(DOWNLOAD_DIR ${BUILD_DIR}/download)
            set(urls ${url})
            if(EXISTS ${dir}/${id}.sha256)
              file(STRINGS ${dir}/${id}.sha256 sha256sum)
              list(GET sha256sum 0 sha256sum)
              set(URL_HASH_COMMAND URL_HASH SHA256=${sha256sum})
              if(ADDON_TARBALL_SOURCE_DIR)
                # Parallel projects can download the same filename. Only read shared archives.
                get_filename_component(archive ${url} NAME)
                if(EXISTS "${ADDON_TARBALL_SOURCE_DIR}/${archive}")
                  file(COPY "${ADDON_TARBALL_SOURCE_DIR}/${archive}" DESTINATION "${DOWNLOAD_DIR}")
                endif()
              elseif(TARBALL_DIR)
                set(DOWNLOAD_DIR ${TARBALL_DIR})
              endif()
              # With a checksum to verify the download, Kodi's mirror is a safe fallback
              # for when the dependency's own site is unavailable
              if(KODI_MIRROR AND NOT url MATCHES "^https?://mirrors\\.(kodi\\.tv|xbmc\\.org)/")
                get_filename_component(archive ${url} NAME)
                list(APPEND urls ${KODI_MIRROR}/build-deps/sources/${archive})
              endif()
            else()
              unset(URL_HASH_COMMAND)
              message(AUTHOR_WARNING "${dir}/${id}.sha256 is missing")
            endif()

            externalproject_add(${id}
                                URL ${urls}
                                ${URL_HASH_COMMAND}
                                DOWNLOAD_DIR ${DOWNLOAD_DIR}
                                CONFIGURE_COMMAND ${CONFIGURE_COMMAND}
                                ${EXTERNALPROJECT_SETUP})
          endif()
        else()
          externalproject_add(${id}
                              SOURCE_DIR ${dir}
                              ${EXTERNALPROJECT_SETUP})
        endif()

        if(deps)
          add_dependencies(${id} ${deps})
        endif()
      endif()

      # if the dependency is available for the target platform add it to the list of the addon's dependencies
      # (even if the target already exists as it still has to be built before the addon)
      if(${platform_found})
        list(APPEND ${addon}_DEPS ${id})
      endif()
    endif()
  endforeach()

  # make the ${addon}_DEPS variable available to the calling script
  set(${addon}_DEPS "${${addon}_DEPS}" PARENT_SCOPE)
endfunction()

