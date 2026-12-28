/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "guilib/GUIMessage.h"
#include "guilib/IGUIContainer.h"
#include "guilib/test/TestGUIStubs.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/URIUtils.h"

#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::GUILIB::TEST;

namespace
{
constexpr int CONTROL_LIST = 450;
constexpr int CONTROL_OK = 413;

class CTestContainer : public IGUIContainer
{
public:
  CTestContainer() : IGUIContainer(0, CONTROL_LIST, 0, 0, 0, 0) {}
  CTestContainer* Clone() const override { return new CTestContainer(*this); }
  std::shared_ptr<CGUIListItem> GetListItem(int offset, unsigned int flag) const override
  {
    return {};
  }
  std::string GetLabel(int info) const override { return {}; }
};

//! \brief The dialog while it picks a writable folder, with the folder it is in selected
class CTestFileBrowser : public CGUIDialogFileBrowser
{
public:
  explicit CTestFileBrowser(const std::string& folder)
  {
    m_browsingForFolders = 2;
    m_bConfirmed = false;
    m_selectedPath = folder;
    m_vecItems->Add(std::make_shared<CFileItem>(folder, true));
    m_viewControl.SetItems(*m_vecItems);
    m_viewControl.AddView(&m_container);
    m_viewControl.SetCurrentView(0);
  }

private:
  CTestContainer m_container;
};
} // unnamed namespace

TEST(TestGUIDialogFileBrowser, PickingAWritableFolderKeepsItsFiles)
{
  const std::string folder{"special://temp/writable/"};
  const std::string path{URIUtils::AddFileToFolder(folder, "1")};
  ASSERT_TRUE(XFILE::CDirectory::Create(folder));
  XFILE::CFile file;
  ASSERT_TRUE(file.OpenForWrite(path, true));
  ASSERT_EQ(4, file.Write("mine", 4));
  file.Close();

  CTestWinSystem winSystem;
  CServiceBroker::RegisterWinSystem(&winSystem);
  CServiceBroker::GetAppMessenger()->SetProcessThread(std::this_thread::get_id());
  {
    CTestGUIComponent gui{CTestGUIComponent::InfoManager::WITH};
    CTestFileBrowser dialog{folder};
    CGUIMessage message{GUI_MSG_CLICKED, CONTROL_OK, 0};
    dialog.OnMessage(message);
    EXPECT_TRUE(dialog.IsConfirmed());
  }
  CServiceBroker::GetAppMessenger()->SetProcessThread({});
  CServiceBroker::UnregisterWinSystem();

  std::vector<uint8_t> content;
  EXPECT_EQ(4, file.LoadFile(path, content));
  CFileItemList items;
  XFILE::CDirectory::GetDirectory(folder, items, "", XFILE::DIR_FLAG_BYPASS_CACHE);
  EXPECT_EQ(1, items.Size());
  XFILE::CDirectory::RemoveRecursive(folder);
}
