set(SOURCES CaptureBlit.cpp
            CaptureComposite.cpp
            CaptureConvert.cpp
            CaptureHandle.cpp
            CaptureMetadata.cpp
            CaptureReadback.cpp
            CaptureService.cpp)

set(HEADERS CaptureBlit.h
            CaptureComposite.h
            CaptureConvert.h
            CaptureHandle.h
            CaptureMetadata.h
            CapturePixels.h
            CaptureReadback.h
            CaptureRequest.h
            CaptureService.h
            CaptureTypes.h)

core_add_library(rendering_capture)
