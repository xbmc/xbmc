set(SOURCES TestFFmpegImage.cpp
            TestGUIColorManager.cpp
            TestGUIControl.cpp
            TestGUIControlFactory.cpp
            TestGUIControlProfiler.cpp
            TestGUIControlGroup.cpp
            TestGUIControlGroupList.cpp
            TestGUIControlGroupMask.cpp
            TestGUIControlGroupMaskD3D.cpp
            TestGUIControlGroupMaskGLES.cpp
            TestGamesGUIInfo.cpp
            TestGUIFixedListContainer.cpp
            TestGUIFontManager.cpp
            TestGUIFontTTF.cpp
            TestGUIImage.cpp
            TestGUIIncludes.cpp
            TestGUIPanelContainer.cpp
            TestGUILabel.cpp
            TestGUIListItemLayout.cpp
            TestGUITextLayout.cpp
            TestGUITexture.cpp
            TestLibraryGUIInfo.cpp
            TestGUIWindowAnimations.cpp
            TestGUIWindowOnAction.cpp
            TestSkinMapManager.cpp
)

core_add_test_library(guilib_test)
