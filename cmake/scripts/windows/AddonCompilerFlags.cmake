if(CMAKE_GENERATOR STREQUAL "Ninja")
  # Ninja uses /showIncludes, which is incompatible with /MP.
  set(ADDON_COMPILER_FLAGS "/Z7")
else()
  set(ADDON_COMPILER_FLAGS "/Zi /MP$ENV{MAXTHREADS}")
endif()
