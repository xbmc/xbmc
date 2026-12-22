set(SOURCES TestWebPageGeometry.cpp
            TestWebViewManager.cpp)

set(HEADERS FakePageLayer.h
            FakeWebBackend.h
            LogText.h)

core_add_test_library(web_test)
