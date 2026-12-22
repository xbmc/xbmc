set(SOURCES TestContentFilterLists.cpp
            TestContentRuleMatcher.cpp
            TestContentRules.cpp
            TestWebApp.cpp
            TestWebBackendFactory.cpp
            TestWebBackendProcess.cpp
            TestWebCdm.cpp
            TestWebChannel.cpp
            TestWebChannelStream.cpp
            TestWebEngineProgram.cpp
            TestWebKeyRouter.cpp
            TestWebKeySystems.cpp
            TestWebMediaReports.cpp
            TestWebPageGeometry.cpp
            TestWebPointer.cpp
            TestWebRemoteKeys.cpp
            TestWebViewManager.cpp)

set(HEADERS FakePageLayer.h
            FakeWebBackend.h
            FakeWebEngineTransport.h
            LogText.h)

core_add_test_library(web_test)
