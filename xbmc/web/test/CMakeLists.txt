set(SOURCES TestContentFilterLists.cpp
            TestContentRuleMatcher.cpp
            TestContentRules.cpp
            TestWebApp.cpp
            TestWebAudioSink.cpp
            TestWebBackendFactory.cpp
            TestWebBackendProcess.cpp
            TestWebCdm.cpp
            TestWebChannel.cpp
            TestWebChannelStream.cpp
            TestWebEngineProgram.cpp
            TestWebKeyRouter.cpp
            TestWebKeySystems.cpp
            TestWebLayers.cpp
            TestWebMediaReports.cpp
            TestWebPageGeometry.cpp
            TestWebPointer.cpp
            TestWebRemoteKeys.cpp
            TestWebTextFocus.cpp
            TestWebViewManager.cpp)

set(HEADERS FakePageLayer.h
            FakeWebBackend.h
            FakeWebEngineTransport.h
            LogText.h)

if(HAS_WEB_BACKEND AND TARGET ${APP_NAME_LC}::WaylandServer)
  list(APPEND SOURCES TestWebAudioServer.cpp)
endif()

if(HAS_WEB_BACKEND AND TARGET ${APP_NAME_LC}::WaylandServer AND TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES TestWebVideoServer.cpp)
endif()

core_add_test_library(web_test)
