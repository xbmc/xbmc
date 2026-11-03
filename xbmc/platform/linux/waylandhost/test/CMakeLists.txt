if(TARGET ${APP_NAME_LC}::WaylandServer AND HAVE_LINUX_MEMFD)
  set(SOURCES TestWaylandHost.cpp)

  core_add_test_library(waylandhost_test)
endif()
