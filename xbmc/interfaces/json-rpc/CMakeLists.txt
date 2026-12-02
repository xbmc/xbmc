set(SOURCES AddonsExecuteAddon.cpp
            AddonsOperations.cpp
            ApplicationOperations.cpp
            AudioLibrary.cpp
            DatabaseOperations.cpp
            FavouritesOperations.cpp
            FileItemHandler.cpp
            FileOperations.cpp
            GUIOperations.cpp
            IJSONRPCAnnouncer.cpp
            InputOperations.cpp
            JSONRPC.cpp
            JSONServiceDescription.cpp
            JSONUtils.cpp
            PlayerOperations.cpp
            PlaylistOperations.cpp
            ProfilesOperations.cpp
            PVREpgFields.cpp
            PVROperations.cpp
            SettingsOperations.cpp
            SystemOperations.cpp
            TextureOperations.cpp
            VideoLibrary.cpp
            VideoLibrarySetSourceContent.cpp)

set(HEADERS AddonsExecuteAddon.h
            AddonsOperations.h
            ApplicationOperations.h
            AudioLibrary.h
            DatabaseOperations.h
            FavouritesOperations.h
            FileItemHandler.h
            FileOperations.h
            GUIOperations.h
            IClient.h
            IJSONRPCAnnouncer.h
            InputOperations.h
            ITransportLayer.h
            JSONRPC.h
            JSONRPCUtils.h
            JSONRPCFields.h
            JSONServiceDescription.h
            JSONUtils.h
            PlayerOperations.h
            PlaylistOperations.h
            PublishedPlayLists.h
            ProfilesOperations.h
            PVREpgFields.h
            PVROperations.h
            SettingsOperations.h
            SystemOperations.h
            TextureOperations.h
            VideoLibrary.h
            VideoLibrarySetSourceContent.h)

core_add_library(jsonrpc_interface)
add_dependencies(${CORE_LIBRARY} generate_json_header)
