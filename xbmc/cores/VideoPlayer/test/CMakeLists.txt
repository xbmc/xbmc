set(SOURCES TestContentGeometrySampler.cpp
            TestDVDAudioCodecPassthrough.cpp
            TestDVDFileInfo.cpp
            TestDVDSubtitlesLibass.cpp
            TestLiveGeometryMonitor.cpp
            TestOverlayRendererUtil.cpp
            TestProcessInfo.cpp
            TestRadioRDSCountries.cpp
            TestRadioRDSLanguages.cpp
            TestSubtitleMargins.cpp
            TestVideoCodecPictureFormat.cpp
            TestVideoHdrBitstream.cpp
            TestVideoPicture.cpp
            TestVideoPlayer.cpp
            TestVideoPlayerAudio.cpp
            TestVideoProcessorAddon.cpp
            TestVideoProcessorChain.cpp
            TestVideoProcessorSchedule.cpp)

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES TestDVDInputStreamBluray.cpp)
endif()

core_add_test_library(videoplayer_test)
