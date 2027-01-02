set(SOURCES TestDatabaseTransactions.cpp
            TestLibraryIds.cpp
            TestMysqlDataset.cpp
            TestSqliteDataset.cpp
            TestVPrepare.cpp)

core_add_test_library(utils_db_test)
