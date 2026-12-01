set(SOURCES BitstreamConverter.cpp
            DolbyVisionRpu.cpp
            HevcSei.cpp
            ItuT35.cpp
            NalUnits.cpp)

set(HEADERS BitReader.h
            BitstreamConverter.h
            DolbyVisionRpu.h
            HevcSei.h
            ItuT35.h
            NalUnits.h)

core_add_library(utils_bitstream)
