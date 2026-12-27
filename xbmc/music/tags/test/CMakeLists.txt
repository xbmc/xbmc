set(SOURCES TestMatroskaTagChapterRanges.cpp
            TestMatroskaTagMapping.cpp
            TestMatroskaTagReaderFFmpeg.cpp
            TestMusicInfoTagLoaderFFmpeg.cpp
            TestMusicInfoTagLoaderMatroska.cpp
            TestTagLoaderTagLib.cpp)

core_add_test_library(musictags_test)
