set(SOURCES TestDNSNameCache.cpp
            TestIpAddress.cpp
            TestNetwork.cpp
            TestNetworkFileItemClassify.cpp
            TestTCPServer.cpp
            TestWebSocket.cpp
            TestZeroconfBrowser.cpp)

if(TARGET ${APP_NAME_LC}::MicroHttpd)
  list(APPEND SOURCES TestWebServer.cpp)
endif()

core_add_test_library(network_test)
