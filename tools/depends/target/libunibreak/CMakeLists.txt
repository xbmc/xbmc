cmake_minimum_required(VERSION 3.15)
project(unibreak LANGUAGES C)

include(GNUInstallDirs)

add_library(unibreak STATIC
            src/unibreakbase.c
            src/unibreakdef.c
            src/linebreak.c
            src/linebreakdata.c
            src/linebreakdef.c
            src/eastasianwidthdef.c
            src/emojidef.c
            src/graphemebreak.c
            src/wordbreak.c)

install(TARGETS unibreak ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES src/unibreakbase.h src/unibreakdef.h src/linebreak.h src/graphemebreak.h src/wordbreak.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
