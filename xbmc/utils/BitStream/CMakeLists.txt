set(SOURCES BitstreamConverter.cpp
            DolbyVisionRpu.cpp
            HevcSei.cpp
            ItuT35.cpp
            NalUnits.cpp
            SeiMessages.cpp)

set(HEADERS BitReader.h
            BitstreamConverter.h
            DolbyVisionRpu.h
            HevcSei.h
            ItuT35.h
            NalUnits.h
            SeiMessages.h)

core_add_library(utils_bitstream)
