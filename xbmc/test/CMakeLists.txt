set(SOURCES TestAutoSwitch.cpp
            TestBackgroundInfoLoader.cpp
            TestBasicEnvironment.cpp
            TestCueDocument.cpp
            TestDateTime.cpp
            TestDateTimeSpan.cpp
            TestEpisodeUtils.cpp
            TestFileItem.cpp
            TestGUILargeTextureManager.cpp
            TestGUIPassword.cpp
            TestMediaManager.cpp
            TestMediaSource.cpp
            TestPasswordManager.cpp
            TestPlayListPlayer.cpp
            TestTextureCache.cpp
            TestTextureCacheJob.cpp
            TestTextureRule.cpp
            TestURLParsing.cpp
            TestUtil.cpp
            TestUtils.cpp)

set(HEADERS TestAnnouncements.h
            TestBasicEnvironment.h
            TestLibrary.h
            TestUtils.h)

core_add_test_library(xbmc_test)
