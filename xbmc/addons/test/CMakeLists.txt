set(SOURCES TestAddonBuilder.cpp
            TestAddonDatabase.cpp
            TestAddonInfoBuilder.cpp
            TestAddonInstaller.cpp
            TestAddonUserData.cpp
            TestAddonVersion.cpp
            TestGetDepsRecursive.cpp
            TestRepository.cpp
            TestResource.cpp
            TestScraper.cpp
            TestSkin.cpp
            TestVFSEntry.cpp
            TestWebEngine.cpp)

core_add_test_library(addons_test)
