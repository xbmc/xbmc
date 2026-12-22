set(SOURCES WebApp.cpp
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
            WebViewManager.cpp)

set(HEADERS IWebBackend.h
            IWebEngineTransport.h
            IWebKeyPolicy.h
            IWebViewOwner.h
            WebApp.h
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
            WebTypes.h
            WebViewManager.h)

core_add_library(web)
