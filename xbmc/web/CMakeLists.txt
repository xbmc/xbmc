set(SOURCES WebPageGeometry.cpp
            WebViewManager.cpp)

set(HEADERS IWebBackend.h
            IWebViewOwner.h
            WebLayers.h
            WebPageGeometry.h
            WebTypes.h
            WebViewManager.h)

core_add_library(web)
