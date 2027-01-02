set(SOURCES TestEvent.cpp
            TestSharedSection.cpp
            TestEndTime.cpp
            TestThread.cpp
            TestTimer.cpp)

set(HEADERS TestHelpers.h)

core_add_test_library(threads_test)
