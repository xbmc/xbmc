set(SOURCES WebBackendProcess.cpp
            WebChannel.cpp
            WebChannelStream.cpp
            WebEngineProgram.cpp
            WebKeyRouter.cpp
            WebPageGeometry.cpp
            WebViewManager.cpp)

set(HEADERS IWebBackend.h
            IWebEngineTransport.h
            IWebKeyPolicy.h
            IWebViewOwner.h
            WebBackendProcess.h
            WebChannel.h
            WebChannelStream.h
            WebEngineProgram.h
            WebKeyRouter.h
            WebLayers.h
            WebPageGeometry.h
            WebTypes.h
            WebViewManager.h)

core_add_library(web)
