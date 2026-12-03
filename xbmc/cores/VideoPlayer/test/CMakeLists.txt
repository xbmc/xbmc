set(SOURCES TestContentGeometrySampler.cpp
            TestDVDAudioCodecPassthrough.cpp
            TestDVDFileInfo.cpp
            TestDVDSubtitlesLibass.cpp
            TestLiveGeometryMonitor.cpp
            TestMediaCodecSurfaceCaptureQueue.cpp
            TestOverlayRendererUtil.cpp
            TestProcessInfo.cpp
            TestRadioRDSCountries.cpp
            TestRadioRDSLanguages.cpp
            TestSubtitleMargins.cpp
            TestVideoCodecPictureFormat.cpp
            TestVideoHdrBitstream.cpp
            TestVideoPicture.cpp
            TestVideoPlayer.cpp
            TestVideoPlayerAudio.cpp)

core_add_test_library(videoplayer_test)
