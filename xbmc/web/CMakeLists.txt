set(SOURCES WebApp.cpp
            WebAudioSink.cpp
            WebBackendProcess.cpp
            WebCdm.cpp
            WebChannel.cpp
            WebChannelStream.cpp
            WebEngineProgram.cpp
            WebKeyRouter.cpp
            WebKeySystems.cpp
            WebMediaReports.cpp
            WebPageGeometry.cpp
            WebRemoteKeys.cpp
            WebTextFocus.cpp
            WebViewManager.cpp)

set(HEADERS IWebBackend.h
            IWebEngineTransport.h
            IWebKeyPolicy.h
            IWebPageVideo.h
            IWebViewOwner.h
            WebApp.h
            WebAudioSink.h
            WebBackendProcess.h
            WebCdm.h
            WebChannel.h
            WebChannelStream.h
            WebEngineProgram.h
            WebKeyRouter.h
            WebKeySystems.h
            WebLayers.h
            WebMediaReports.h
            WebPageGeometry.h
            WebPointer.h
            WebRemoteKeys.h
            WebTextFocus.h
            WebTypes.h
            WebViewManager.h)

if(TARGET ${APP_NAME_LC}::OpenGLES AND "gbm" IN_LIST CORE_PLATFORM_NAME_LC)
  list(APPEND SOURCES WebPageVideo.cpp)
  list(APPEND HEADERS WebPageVideo.h)
endif()

core_add_library(web)
