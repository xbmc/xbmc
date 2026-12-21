set(SOURCES TestCCBitstreamParser.cpp
            TestDVDDemuxCC.cpp
            TestDVDDemuxClient.cpp
            TestDVDDemuxFFmpeg.cpp
            TestDVDDemuxUtils.cpp
            TestDemuxMultiSource.cpp)

core_add_test_library(dvddemuxers_test)
