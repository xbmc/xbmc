set(SOURCES TestAddonBuilder.cpp
            TestAddonDatabase.cpp
            TestAddonDll.cpp
            TestAddonInfoBuilder.cpp
            TestAddonInstaller.cpp
            TestAddonVersion.cpp
            TestGetDepsRecursive.cpp
            TestRepository.cpp
            TestResource.cpp
            TestScraper.cpp
            TestSkin.cpp
            TestVFSEntry.cpp)

core_add_test_library(addons_test)
