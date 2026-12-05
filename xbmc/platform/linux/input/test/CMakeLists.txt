if("gbm" IN_LIST CORE_PLATFORM_NAME_LC AND TARGET ${APP_NAME_LC}::LibInput)
  set(SOURCES TestLibInputTouch.cpp)

  core_add_test_library(linux_input_test)
endif()
