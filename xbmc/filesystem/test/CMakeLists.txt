set(SOURCES TestAddonsPaths.cpp
            TestAudioBookFileDirectory.cpp
            TestDAVCommon.cpp
            TestDataFile.cpp
            TestDataURI.cpp
            TestDirectory.cpp
            TestDirectoryCache.cpp
            TestDiscDirectoryHelper.cpp
            TestFile.cpp
            TestFileCache.cpp
            TestFileDirectoryFactory.cpp
            TestFileFactory.cpp
            TestFTPParse.cpp
            TestLibraryPaths.cpp
            TestSmartPlaylistDirectory.cpp
            TestSourcesDirectory.cpp
            TestVideoDatabaseFile.cpp
            TestCurlHttpClient.cpp
            TestCurlFile.cpp
            TestZipFile.cpp
            TestZipManager.cpp)

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES TestBlurayDirectory.cpp
                      TestBlurayDiscCache.cpp
                      TestBlurayPlaylistHints.cpp
                      TestDiscDirectoryHelperProject.cpp
                      TestM2TSParser.cpp
                      TestMovieObjectParser.cpp
                      TestNavigationCommand.cpp
                      TestProjectParser.cpp
                      TestStreamParser.cpp)
endif()

if(TARGET ${APP_NAME_LC}::Udfread)
  list(APPEND SOURCES TestUDFBlockInput.cpp
                      TestUDFContext.cpp)

  if(TARGET ${APP_NAME_LC}::Bluray)
    list(APPEND SOURCES TestBlurayDirectoryUDF.cpp)
  endif()
endif()

if(TARGET ${APP_NAME_LC}::MicroHttpd)
  list(APPEND SOURCES TestHTTPDirectory.cpp
                      TestCurlFileSeek.cpp
                      TestCurlHttpClientNetwork.cpp
                      TestZipManagerReplacedZip.cpp)
endif()

if(TARGET ${APP_NAME_LC}::NFS)
  list(APPEND SOURCES TestNfsFile.cpp)
endif()

if(ENABLE_UPNP)
  list(APPEND SOURCES TestNptXbmcFile.cpp)
endif()

core_add_test_library(filesystem_test)
if(ENABLE_STATIC_LIBS AND ENABLE_UPNP)
  target_link_libraries(filesystem_test PRIVATE upnp)
endif()
