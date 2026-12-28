set(SOURCES TestWebChannel.cpp
            TestWebChannelStream.cpp
            TestWebEngineProgram.cpp
            TestWebKeyRouter.cpp
            TestWebPageGeometry.cpp
            TestWebViewManager.cpp)

set(HEADERS FakePageLayer.h
            FakeWebBackend.h
            LogText.h)

core_add_test_library(web_test)
