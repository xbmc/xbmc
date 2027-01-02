set(SOURCES TestAutoSwitch.cpp
            TestBackgroundInfoLoader.cpp
            TestBasicEnvironment.cpp
            TestCueDocument.cpp
            TestDateTime.cpp
            TestDateTimeSpan.cpp
            TestEpisodeUtils.cpp
            TestFileItem.cpp
            TestGUIPassword.cpp
            TestGUILargeTextureManager.cpp
            TestLangInfo.cpp
            TestMediaManager.cpp
            TestMediaSource.cpp
            TestPasswordManager.cpp
            TestPlayListPlayer.cpp
            TestTextureCacheJob.cpp
            TestURL.cpp
            TestUtil.cpp
            TestUtils.cpp)

set(HEADERS TestBasicEnvironment.h
            TestUtils.h)

core_add_test_library(xbmc_test)
