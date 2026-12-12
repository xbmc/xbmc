# Dependencies share one install prefix, so its key covers all selected recipes.
set(depends_inputs ${CMAKE_CURRENT_LIST_FILE}
                   ${PROJECT_SOURCE_DIR}/CMakeLists.txt
                   ${CORE_SOURCE_DIR}/cmake/scripts/common/HandleDepends.cmake
                   ${CMAKE_CURRENT_LIST_DIR}/AddonCompilerFlags.cmake
                   ${CMAKE_USER_MAKE_RULES_OVERRIDE}
                   ${CMAKE_USER_MAKE_RULES_OVERRIDE_CXX}
                   ${CMAKE_TOOLCHAIN_FILE})
foreach(id IN LISTS addons_with_depends)
  file(GLOB_RECURSE recipes "${${id}_DEPENDS_DIR}/*")
  list(APPEND depends_inputs ${recipes})
endforeach()

string(TOUPPER "${CMAKE_BUILD_TYPE}" depends_config)
set(depends_key "${CMAKE_SYSTEM_NAME};${CMAKE_SYSTEM_VERSION};${ADDON_SYSTEM_PROCESSOR};${CPU};$ENV{WindowsSDKVersion}"
                "${CMAKE_C_COMPILER};${CMAKE_C_COMPILER_VERSION};$ENV{VCToolsVersion}"
                "${CMAKE_CXX_COMPILER};${CMAKE_CXX_COMPILER_VERSION};${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}"
                "${CMAKE_C_FLAGS_${depends_config}};${CMAKE_CXX_FLAGS_${depends_config}}"
                "$ENV{CL};$ENV{_CL_}"
                "${CMAKE_VERSION};${CMAKE_GENERATOR};${BUILD_ARGS};${ADDON_EXTRA_ARGS}")
foreach(input IN LISTS depends_inputs)
  file(SHA256 "${input}" digest)
  string(APPEND depends_key ";${input}=${digest}")
endforeach()
string(SHA256 depends_hash "${depends_key}")

set(cached_depends "${ADDON_DEPENDS_CACHE}/${depends_hash}/output")
if(EXISTS "${cached_depends}/.build-hash")
  # PrepareEnv already installed the headers and CMake helpers for this Kodi checkout.
  file(COPY "${cached_depends}/" DESTINATION "${ADDON_DEPENDS_PATH}"
       PATTERN "${APP_NAME_LC}" EXCLUDE PATTERN ".build-hash" EXCLUDE)
  set(addon_depends_restored TRUE)
  message(STATUS "Restored binary add-on dependencies from ${cached_depends}")
endif()
file(WRITE "${ADDON_DEPENDS_PATH}/.build-hash.pending" "${depends_hash}\n")
