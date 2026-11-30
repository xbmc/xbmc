set(SOURCES DialogGameIndicators.cpp
            DialogGameAchievements.cpp
            DialogGameAdvancedSettings.cpp
            DialogGameLeaderboards.cpp
            DialogGameLeaderboardEntries.cpp
            LeaderboardUtils.cpp
            DialogGameOSD.cpp
            DialogGameOSDHelp.cpp
            DialogGameSaves.cpp
            DialogGameShaderParameters.cpp
            DialogGameStretchMode.cpp
            DialogGameVideoFilter.cpp
            DialogGameVideoRotation.cpp
            DialogGameVideoSelect.cpp
            DialogGameVolume.cpp
            DialogInGameSaves.cpp
            VideoFilterList.cpp
)

set(HEADERS DialogGameIndicators.h
            DialogGameAchievements.h
            DialogGameAdvancedSettings.h
            DialogGameLeaderboards.h
            DialogGameLeaderboardEntries.h
            LeaderboardUtils.h
            DialogGameOSD.h
            DialogGameOSDHelp.h
            DialogGameSaves.h
            DialogGameShaderParameters.h
            DialogGameStretchMode.h
            DialogGameVideoFilter.h
            DialogGameVideoRotation.h
            DialogGameVideoSelect.h
            DialogGameVolume.h
            DialogInGameSaves.h
            VideoFilterList.h
)

core_add_library(gameosddialogs)

if(ENABLE_TESTING)
  add_subdirectory(test)
endif()
