set(SOURCES WebKeyRouter.cpp
            WebPageGeometry.cpp
            WebViewManager.cpp)

set(HEADERS IWebBackend.h
            IWebKeyPolicy.h
            IWebViewOwner.h
            WebKeyRouter.h
            WebLayers.h
            WebPageGeometry.h
            WebTypes.h
            WebViewManager.h)

core_add_library(web)
