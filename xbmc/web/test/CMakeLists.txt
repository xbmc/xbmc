set(SOURCES TestWebKeyRouter.cpp
            TestWebPageGeometry.cpp
            TestWebViewManager.cpp)

set(HEADERS FakePageLayer.h
            FakeWebBackend.h)

core_add_test_library(web_test)
