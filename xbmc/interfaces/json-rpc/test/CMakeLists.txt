set(SOURCES TestAddonsExecuteAddon.cpp
            TestAudioLibrary.cpp
            TestFileItemHandler.cpp
            TestFileOperations.cpp
            TestJSONRPCErrorData.cpp
            TestJSONRPCPermission.cpp
            TestJSONRPCStatus.cpp
            TestJSONServiceDescription.cpp
            TestPVREpgFields.cpp
            TestPlayerGetActivePlayers.cpp
            TestPlayerOpenDirectory.cpp
            TestSetConfiguration.cpp
            TestSettingsLevel.cpp
            TestStreamObjects.cpp
            TestVideoLibraryPlaybackState.cpp
            TestVideoLibrarySetSourceContent.cpp)

core_add_test_library(jsonrpc_test)
