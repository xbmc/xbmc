# WebAssembly (Emscripten) architecture setup
include(cmake/scripts/wasm/Linkers.txt)

set(CORE_MAIN_SOURCE ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/main.cpp)

list(APPEND ARCH_DEFINES -DTARGET_POSIX -DTARGET_WASM)
set(PLATFORM_DIR platform/wasm)
set(PLATFORMDEFS_DIR platform/posix)

set(CMAKE_SYSTEM_NAME Emscripten)

if(WITH_ARCH)
  set(ARCH ${WITH_ARCH})
else()
  set(ARCH wasm32-unknown-emscripten)
endif()

if(WITH_CPU)
  set(CPU ${WITH_CPU})
else()
  set(CPU wasm32)
endif()

set(NEON False)

# Cannot run unit tests on host
set(HOST_CAN_EXECUTE_TARGET FALSE)

# Prefer internal libs when cross-compiling to wasm (typical for depends builds)
set(USE_INTERNAL_LIBS ON)

set(APP_BINARY_SUFFIX ".js")

# emcc --profiling keeps function names in the build so browser DevTools can
# attribute samples; it is off by default because it inflates the binary.
option(ENABLE_WASM_PROFILING "Enable Emscripten --profiling (CPU profiling in browser DevTools)" OFF)
option(ENABLE_WASM_DEV_PROXY "Route cross-origin requests through tools/wasm/serve.py's /proxy" OFF)

# Threading + memory (COOP/COEP headers required in HTML for pthreads).
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  add_link_options(
    "-pthread"
    "SHELL:-sMIN_CHROME_VERSION=85"
    "SHELL:-sPTHREAD_POOL_SIZE=16"
    "SHELL:-sINITIAL_MEMORY=512MB"
    "SHELL:-sSTACK_SIZE=5MB"
    "SHELL:-sPROXY_TO_PTHREAD"
    "SHELL:-sMIN_WEBGL_VERSION=2"
    "SHELL:-sMAX_WEBGL_VERSION=2"
    # The WebGL context lives on the browser main thread; GL calls from the Kodi
    # pthread are proxied to it and presented with wasm_webgl_commit_frame().
    "SHELL:-sOFFSCREEN_FRAMEBUFFER=1"
    "SHELL:-sGL_SUPPORT_EXPLICIT_SWAP_CONTROL=1"
    "SHELL:-lidbfs.js"
    "SHELL:-sLZ4"
    # ${APP_NAME_LC}.data is packed apart from the link, see WASM_PRELOADS.
    "SHELL:-sFORCE_FILESYSTEM"
    # Keeps __wasm_init_memory and main small. The browser optimises both during start, which takes
    # over 100 MB when they are huge.
    "SHELL:-sBINARYEN_EXTRA_PASSES=--skip-pass=memory-packing,--one-caller-inline-max-function-size=1000"
    "SHELL:-lembind"
    # kodi_pre.js uses Module.ccall('kodi_wasm_dispatch_paste', ...) for clipboard paste.
    "SHELL:-sEXPORTED_RUNTIME_METHODS=ccall,cwrap"
    "SHELL:-sMAIN_MODULE=2"
    "SHELL:-sEXPORTED_FUNCTIONS=@${CMAKE_SOURCE_DIR}/cmake/scripts/wasm/addon-exports.txt"
    "SHELL:--pre-js ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/kodi_pre.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/windowing/wasm/webgl_commit.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/audio_worklet.js"
    # BSD sockets over the Tizen Sockets Extension; falls back to the upstream
    # implementation in ordinary browsers.
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/network/tizen_sockets.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/DVDCodecs/Video/webcodecs_bridge.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/device_folder.js"
    # Media backends: the <video> layer, Media Source Extensions and Samsung's Tizen WASM
    # Player, which is unused outside Samsung TVs.
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/media_layer.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/mse_bridge.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/eme_bridge.js"
    "SHELL:--js-library ${CMAKE_SOURCE_DIR}/xbmc/platform/wasm/tizen_emss.js"
  )

  # Exported by the linker, so that side modules get libGL's wrappers, which proxy to the
  # thread owning the WebGL context.
  file(STRINGS ${CMAKE_SOURCE_DIR}/cmake/scripts/wasm/addon-exports-gl.txt _wasm_gl_exports
       REGEX "^[^#]")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
               ${CMAKE_SOURCE_DIR}/cmake/scripts/wasm/addon-exports-gl.txt)
  foreach(_sym IN LISTS _wasm_gl_exports)
    add_link_options("SHELL:-Wl,--export-if-defined=${_sym}")
  endforeach()

  # tizen_sockets.js returns one getaddrinfo() node per address, and older
  # Emscripten freeaddrinfo() frees only the first one.
  if(EMSCRIPTEN_VERSION AND EMSCRIPTEN_VERSION VERSION_LESS 6.0.10)
    message(WARNING "Emscripten ${EMSCRIPTEN_VERSION} leaks getaddrinfo() results on Tizen; use 6.0.10 or later")
  endif()

  # ---------------------------------------------------------------------------
  # Debug vs Release
  #
  # Debug mode (-DCMAKE_BUILD_TYPE=Debug):
  #   - No optimization, full DWARF symbols (usable in browser DevTools).
  #   - ASSERTIONS=2: extra Emscripten runtime checks + pointer validity tests.
  #   - SAFE_HEAP=1: instrument every heap load/store; catches null-pointer
  #     dereferences and bad casts that otherwise show as opaque JS TypeErrors.
  #   - STACK_OVERFLOW_CHECK=2: canary on every function entry/exit.
  #   - Exception catching enabled: C++ exceptions surface with a message
  #     rather than silently aborting.
  #
  # Release mode: Emscripten/CMake defaults, which disable assertions in
  # optimized builds.
  # ---------------------------------------------------------------------------
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-g -O0)
    add_link_options(
      "-g -gsource-map"
      "SHELL:-sASSERTIONS=2"
      "SHELL:-sSAFE_HEAP=1"
      "SHELL:-sSTACK_OVERFLOW_CHECK=2"
      "SHELL:-sDISABLE_EXCEPTION_CATCHING=0"
      "SHELL:--source-map-base=http://localhost:8080/"
    )
    message(STATUS "WASM: Debug build — SAFE_HEAP + DWARF symbols + source maps enabled")
  endif()

  if(ENABLE_WASM_PROFILING)
    add_compile_options(--profiling)
    add_link_options(--profiling)
    message(STATUS "WASM: Emscripten --profiling enabled (ENABLE_WASM_PROFILING=ON)")
  endif()

  if(ENABLE_WASM_DEV_PROXY)
    add_link_options("SHELL:--pre-js ${CMAKE_SOURCE_DIR}/tools/wasm/dev_proxy_pre.js")
    message(STATUS "WASM: cross-origin requests routed through serve.py's /proxy (ENABLE_WASM_DEV_PROXY=ON)")
  endif()
endif()

# Preload Kodi data directories into the Emscripten virtual filesystem under /kodi.
# The data is copied into the build tree by cmake install rules; we reference it from there.
set(WASM_PRELOAD_ROOT "${CMAKE_BINARY_DIR}")
set(WASM_VFS_PREFIX "/kodi")
set(WASM_PRELOADS "")
foreach(_dir addons media system userdata)
  list(APPEND WASM_PRELOADS "${WASM_PRELOAD_ROOT}/${_dir}@${WASM_VFS_PREFIX}/${_dir}")
endforeach()

# Binary add-ons built by the depends system install here.
if(EXISTS ${DEPENDS_PATH}/addons)
  list(APPEND WASM_PRELOADS "${DEPENDS_PATH}/addons@${WASM_VFS_PREFIX}/addons")
endif()

set(ENABLE_UPNP OFF CACHE BOOL "UPnP not available in browser" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "Tests do not run in browser" FORCE)
set(ADDONS_CONFIGURE_AT_STARTUP OFF CACHE BOOL "Do not configure binary addons at startup in WASM" FORCE)
set(ENABLE_OPTICAL OFF CACHE BOOL "No optical drives in browser" FORCE)
set(ENABLE_DVDCSS OFF CACHE BOOL "libdvdcss disabled for WASM" FORCE)
set(ENABLE_AIRTUNES OFF CACHE BOOL "AirTunes not available in browser" FORCE)
set(ENABLE_EVENTCLIENTS OFF CACHE BOOL "Event clients not used for WASM" FORCE)
set(ENABLE_INTERNAL_FFMPEG ON CACHE BOOL "No system FFmpeg for Emscripten" FORCE)
set(ENABLE_INTERNAL_OPUS ON CACHE BOOL "Enable internal opus?")

