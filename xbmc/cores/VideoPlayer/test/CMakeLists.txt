set(SOURCES TestDVDSubtitlesLibass.cpp
            TestOverlayRendererUtil.cpp
            TestVideoCodecPictureFormat.cpp
            TestVideoPlayer.cpp)

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES TestDVDInputStreamBluray.cpp)
endif()

core_add_test_library(videoplayer_test)
