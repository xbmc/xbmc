/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DialogGameVideoFilter.h"

#include "ServiceBroker.h"
#include "addons/AddonInstaller.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonType.h"
#include "cores/RetroPlayer/guibridge/GUIGameVideoHandle.h"
#include "cores/RetroPlayer/rendering/RenderVideoSettings.h"
#include "cores/RetroPlayer/shaders/ShaderPresetFactory.h"
#include "dialogs/GUIDialogContextMenu.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/File.h"
#include "games/GameServices.h"
#include "games/dialogs/DialogGameDefines.h"
#include "games/dialogs/osd/DialogGameShaderParameters.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "jobs/JobManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/GameSettings.h"
#include "settings/MediaSettings.h"
#include "settings/MediaSourceSettings.h"
#include "storage/MediaManager.h"
#include "threads/SystemClock.h"
#include "utils/ArtTypes.h"
#include "utils/DefaultArt.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <optional>
#include <stdlib.h>
#include <utility>

using namespace KODI;
using namespace GAME;
using namespace std::chrono_literals;

namespace
{

constexpr const char* PRESETS_ADDON_NAME = "game.shader.presets";
constexpr const char* ICON_VIDEO = "";

// Window property telling the skin which way the filters moved to another
// category: "next" or "previous"
constexpr const char* PROPERTY_CATEGORY_MOVE = "categorymove";

// Item properties: a filter's place in the list of filters, and the action of
// an item that isn't a filter
constexpr const char* PROPERTY_LIST_INDEX = "game.videofilter.listindex";
constexpr const char* PROPERTY_ACTION = "game.videofilter.action";
constexpr const char* ACTION_ADD = "add";

#if defined(HAS_GL) || defined(HAS_GLES)
constexpr const char* PRESET_MASK = ".glslp";
#else
constexpr const char* PRESET_MASK = ".cgp";
#endif

// Long enough for a skin to slide the new filters in, as Kodi resets an
// animation whose condition ends before it does
constexpr auto CATEGORY_MOVE_TIME = 400ms;

struct ScalingMethodProperties
{
  int nameIndex;
  int categoryIndex;
  RETRO::SCALINGMETHOD scalingMethod;
};

const std::vector<ScalingMethodProperties> scalingMethods = {
    {16301, 16296, RETRO::SCALINGMETHOD::NEAREST},
    {16302, 16297, RETRO::SCALINGMETHOD::LINEAR},
};

// Kodi's own strings, as GetLocalizedString() gives the shader add-on's
std::string Localize(uint32_t code)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(code);
}

// Helper function
void GetProperties(const CFileItem& item, std::string& videoFilter)
{
  videoFilter = item.GetProperty("game.videofilter").asString();
}

std::string GetCategory(const CFileItem& item)
{
  // An item that adds a filter ends the category it adds to
  if (item.HasProperty(PROPERTY_ACTION))
    return item.GetLabel2();

  RETRO::CRenderVideoSettings videoSettings;
  videoSettings.SetVideoFilter(item.GetProperty("game.videofilter").asString());

  // Shader presets are grouped by their category. The scaling methods, and the
  // "Get more..." button, share a category of their own.
  if (!videoSettings.GetShaderPreset().empty())
    return item.GetLabel2();

  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16298); // "Built-in"
}

std::string GetCategoryLabel(const VideoFilterEntry& entry)
{
  return entry.category.empty() ? Localize(128) : entry.category; // "General"
}

// Add a filter after the last one shown in a category
void AddToCategory(std::vector<VideoFilterEntry>& entries,
                   VideoFilterEntry entry,
                   const std::string& category)
{
  entry.category = category == Localize(128) ? "" : category; // "General"

  auto position = entries.end();
  for (auto it = entries.begin(); it != entries.end(); ++it)
  {
    if (GetCategoryLabel(*it) == category)
    {
      position = it + 1;
      entry.category = it->category;
    }
  }
  entries.insert(position, std::move(entry));
}

} // namespace

CDialogGameVideoFilter::CDialogGameVideoFilter()
  : CDialogGameVideoSelect(WINDOW_DIALOG_GAME_VIDEO_FILTER)
{
}

std::string CDialogGameVideoFilter::GetHeading()
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35225); // "Video filter"
}

bool CDialogGameVideoFilter::OnMessage(CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_CLICKED &&
      message.GetSenderId() == static_cast<int>(CONTROL_VIDEO_CATEGORIES))
  {
    const int actionId = message.GetParam1();
    if (actionId == ACTION_SELECT_ITEM || actionId == ACTION_MOUSE_LEFT_CLICK)
    {
      // A tap moves focus on before FrameMove() sees the category it chose
      UpdateCategory();
      m_choosingCategory = true;
      SET_CONTROL_FOCUS(CONTROL_VIDEO_THUMBS, 0);
      return true;
    }
  }

  return CDialogGameVideoSelect::OnMessage(message);
}

bool CDialogGameVideoFilter::OnAction(const CAction& action)
{
  if ((action.GetID() == ACTION_MOVE_RIGHT && MoveAcrossCategories(true)) ||
      (action.GetID() == ACTION_MOVE_LEFT && MoveAcrossCategories(false)))
    return true;

  return CDialogGameVideoSelect::OnAction(action);
}

void CDialogGameVideoFilter::FrameMove()
{
  if (m_categoryMoveDelay > 0)
  {
    if (--m_categoryMoveDelay == 0)
    {
      SetProperty(PROPERTY_CATEGORY_MOVE, m_categoryMove);
      m_categoryMoveStart = std::chrono::steady_clock::now();
    }
  }
  else if (!m_categoryMove.empty() &&
           std::chrono::steady_clock::now() - m_categoryMoveStart >= CATEGORY_MOVE_TIME)
  {
    m_categoryMove.clear();
    SetProperty(PROPERTY_CATEGORY_MOVE, "");
  }

  const CGUIControl* categories = GetControl(CONTROL_VIDEO_CATEGORIES);
  const CGUIControl* filters = GetControl(CONTROL_VIDEO_THUMBS);
  if (categories != nullptr && categories->HasFocus())
  {
    UpdateCategory();
    m_choosingCategory = true;
  }
  else if (m_choosingCategory && filters != nullptr && filters->HasFocus())
  {
    // Moving down from the categories applies the highlighted filter, which a
    // refreshed list leaves unapplied
    m_choosingCategory = false;
    m_focusedItemIndex = static_cast<unsigned int>(m_shownItems.size());
  }

  CDialogGameVideoSelect::FrameMove();
}

void CDialogGameVideoFilter::UpdateCategory()
{
  const auto* categories =
      dynamic_cast<const CGUIBaseContainer*>(GetControl(CONTROL_VIDEO_CATEGORIES));
  if (categories == nullptr)
    return;

  const int categoryIndex = categories->GetSelectedItem();
  if (categoryIndex >= 0 && static_cast<unsigned int>(categoryIndex) != m_categoryIndex &&
      static_cast<unsigned int>(categoryIndex) < m_categories.size())
  {
    m_categoryIndex = categoryIndex;
    RefreshList();
  }
}

bool CDialogGameVideoFilter::MoveAcrossCategories(bool forward)
{
  if (!HasCategories() || m_categories.size() < 2 || m_shownItems.empty())
    return false;

  const auto* filters = dynamic_cast<const CGUIBaseContainer*>(GetControl(CONTROL_VIDEO_THUMBS));
  if (filters == nullptr || !filters->HasFocus())
    return false;

  const int lastIndex = static_cast<int>(m_shownItems.size()) - 1;
  if (filters->GetSelectedItem() != (forward ? lastIndex : 0))
    return false;

  // The last category leads back round to the first
  const auto categoryCount = static_cast<unsigned int>(m_categories.size());
  m_categoryIndex = (m_categoryIndex + (forward ? 1 : categoryCount - 1)) % categoryCount;

  CGUIMessage selectCategory(GUI_MSG_ITEM_SELECT, GetID(), CONTROL_VIDEO_CATEGORIES,
                             m_categoryIndex);
  OnMessage(selectCategory);

  RefreshList();

  // Carry on from the side the player came in from, applying that filter
  const unsigned int index = forward ? 0 : static_cast<unsigned int>(m_shownItems.size()) - 1;
  CGUIMessage selectFilter(GUI_MSG_ITEM_SELECT, GetID(), CONTROL_VIDEO_THUMBS, index);
  OnMessage(selectFilter);
  m_focusedItemIndex = static_cast<unsigned int>(m_shownItems.size());
  OnItemFocus(index);

  AnnounceCategoryMove(forward);

  return true;
}

void CDialogGameVideoFilter::AnnounceCategoryMove(bool forward)
{
  m_categoryMove = forward ? "next" : "previous";

  // Already waiting to tell the skin
  if (m_categoryMoveDelay > 0)
    return;

  // During the last move's slide, the property is cleared first, for long
  // enough that the skin sees it change and starts another
  if (!GetProperty(PROPERTY_CATEGORY_MOVE).asString().empty())
  {
    SetProperty(PROPERTY_CATEGORY_MOVE, "");
    m_categoryMoveDelay = 2;
    return;
  }

  SetProperty(PROPERTY_CATEGORY_MOVE, m_categoryMove);
  m_categoryMoveStart = std::chrono::steady_clock::now();
}

void CDialogGameVideoFilter::OnInitWindow()
{
  CDialogGameVideoSelect::OnInitWindow();

  BindCategories();

  // The highlighted filter is the one in use, so when the configured filter
  // is gone the one highlighted in its place is applied
  m_focusedItemIndex = static_cast<unsigned int>(m_shownItems.size());
}

void CDialogGameVideoFilter::PreInit()
{
  m_items.Clear();
  m_videoFilterList.Load();

  InitScalingMethods();
  InitVideoFilters();
  InitGetMoreButton();
  InitAddButtons();

  if (m_items.Size() == 0)
  {
    CFileItemPtr item = std::make_shared<CFileItem>(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(231)); // "None"
    m_items.Add(std::move(item));
  }

  InitCategories();
}

void CDialogGameVideoFilter::InitScalingMethods()
{
  if (m_gameVideoHandle)
  {
    for (const auto& scalingMethodProps : scalingMethods)
    {
      if (m_gameVideoHandle->SupportsScalingMethod(scalingMethodProps.scalingMethod))
      {
        RETRO::CRenderVideoSettings videoSettings;
        videoSettings.SetScalingMethod(scalingMethodProps.scalingMethod);

        CFileItemPtr item = std::make_shared<CFileItem>(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                scalingMethodProps.nameIndex));
        item->SetLabel2(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
            scalingMethodProps.categoryIndex));
        item->SetProperty("game.videofilter", CVariant{videoSettings.GetVideoFilter()});
        item->SetArt(ART::TYPE::ICON, ICON_VIDEO);
        m_items.Add(std::move(item));
      }
    }
  }
}

void CDialogGameVideoFilter::InitVideoFilters()
{
  const std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  for (size_t i = 0; i < entries.size(); ++i)
  {
    const std::string presetPath = m_videoFilterList.GetPresetPath(entries[i]);
    if (!CServiceBroker::GetGameServices().VideoShaders().CanLoadPreset(presetPath))
      continue;

    auto item{std::make_shared<CFileItem>(entries[i].name)};
    item->SetLabel2(GetCategoryLabel(entries[i]));
    item->SetProperty("game.videofilter", CVariant{presetPath});
    item->SetProperty(PROPERTY_LIST_INDEX, CVariant{static_cast<uint64_t>(i)});
    item->SetArt(ART::TYPE::ICON, ICON_VIDEO);

    m_items.Add(std::move(item));
  }
}

void CDialogGameVideoFilter::InitGetMoreButton()
{
  using namespace ADDON;

  CAddonMgr& addonManager = CServiceBroker::GetAddonMgr();

  // Show the "Get more" icon if add-on is disabled or missing
  bool showGetMore = false;

  if (addonManager.IsAddonInstalled(PRESETS_ADDON_NAME))
  {
    if (addonManager.IsAddonDisabled(PRESETS_ADDON_NAME))
      showGetMore = true;
  }
  else
  {
    // Check if the add-on is in a remote repo
    VECADDONS addons;
    if (addonManager.GetInstallableAddons(addons, AddonType::SHADERDLL) && !addons.empty())
      showGetMore = true;
  }

  if (showGetMore)
  {
    auto item = std::make_shared<CFileItem>(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(21452)); // "Get more..."
    item->SetArt(ART::TYPE::ICON, ART::DEFAULT::ADD_SOURCE);
    m_items.Add(std::move(item));
  }
}

void CDialogGameVideoFilter::InitAddButtons()
{
  std::vector<std::string> categories = GetFilterCategories();

  // With no filters left, "General" holds the item that adds one
  if (categories.empty() && !m_videoFilterList.GetPresetsFolder().empty())
    categories.emplace_back(Localize(128)); // "General"

  for (const std::string& category : categories)
  {
    auto addItem = std::make_shared<CFileItem>(Localize(35491)); // "Add filter..."
    addItem->SetLabel2(category);
    addItem->SetProperty(PROPERTY_ACTION, CVariant{ACTION_ADD});
    addItem->SetArt(ART::TYPE::ICON, ART::DEFAULT::ADD_SOURCE);
    m_items.Add(std::move(addItem));
  }
}

std::vector<std::string> CDialogGameVideoFilter::GetFilterCategories() const
{
  std::vector<std::string> categories;
  for (const auto& item : m_items)
  {
    if (item->HasProperty(PROPERTY_LIST_INDEX) &&
        std::ranges::find(categories, item->GetLabel2()) == categories.end())
      categories.emplace_back(item->GetLabel2());
  }

  return categories;
}

void CDialogGameVideoFilter::InitCategories()
{
  m_categories.clear();
  m_categoryIndex = 0;

  const ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();

  for (const auto& item : m_items)
  {
    std::string category = GetCategory(*item);

    auto it = std::ranges::find(m_categories, category);
    if (it == m_categories.end())
      it = m_categories.insert(m_categories.end(), std::move(category));

    // An item that adds a filter has no filter, like the game's default
    if (item->HasProperty(PROPERTY_ACTION))
      continue;

    std::string videoFilter;
    GetProperties(*item, videoFilter);
    if (videoFilter == gameSettings.VideoFilter())
      m_categoryIndex = static_cast<unsigned int>(std::distance(m_categories.begin(), it));
  }
}

void CDialogGameVideoFilter::BindCategories()
{
  if (!HasCategories())
    return;

  CFileItemList items;
  for (const auto& category : m_categories)
    items.Add(std::make_shared<CFileItem>(category));

  CGUIMessage msg(GUI_MSG_LABEL_BIND, GetID(), CONTROL_VIDEO_CATEGORIES, m_categoryIndex, 0,
                  &items);
  OnMessage(msg);
}

bool CDialogGameVideoFilter::HasCategories()
{
  return GetControl(CONTROL_VIDEO_CATEGORIES) != nullptr;
}

void CDialogGameVideoFilter::GetItems(CFileItemList& items)
{
  m_shownItems.clear();

  // Skins without a category list show every filter in one row, and the last
  // item that adds a filter
  const bool showAll = !HasCategories();

  for (int i = 0; i < m_items.Size(); ++i)
  {
    const CFileItemPtr item = m_items[i];
    if (showAll ? !item->HasProperty(PROPERTY_ACTION) || i == m_items.Size() - 1
                : GetCategory(*item) == m_categories[m_categoryIndex])
    {
      items.Add(item);
      m_shownItems.push_back(item);
    }
  }
}

void CDialogGameVideoFilter::OnItemFocus(unsigned int index)
{
  // A filter is applied when the player moves to it. A refreshed list, such as
  // another category's, can leave one highlighted that isn't in use.
  if (index >= m_shownItems.size() || index == m_focusedItemIndex)
    return;

  m_focusedItemIndex = index;
  if (!m_refreshingList)
    ApplyVideoFilter(*m_shownItems[index]);
}

void CDialogGameVideoFilter::ApplyVideoFilter(const CFileItem& item)
{
  std::string videoFilter;
  GetProperties(item, videoFilter);
  if (videoFilter.empty())
    return;

  ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();

  if (gameSettings.VideoFilter() != videoFilter)
  {
    gameSettings.SetVideoFilter(videoFilter);
    gameSettings.NotifyObservers(ObservableMessageSettingsChanged);
  }
}

unsigned int CDialogGameVideoFilter::GetFocusedItem() const
{
  const ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();

  for (unsigned int i = 0; i < m_shownItems.size(); i++)
  {
    if (m_shownItems[i]->HasProperty(PROPERTY_ACTION))
      continue;

    std::string videoFilter;
    GetProperties(*m_shownItems[i], videoFilter);

    if (videoFilter == gameSettings.VideoFilter())
    {
      return i;
    }
  }

  return 0;
}

void CDialogGameVideoFilter::PostExit()
{
  m_items.Clear();
  m_shownItems.clear();
  m_categories.clear();
  m_choosingCategory = false;
  m_categoryMove.clear();
  m_categoryMoveDelay = 0;
  SetProperty(PROPERTY_CATEGORY_MOVE, "");
}

bool CDialogGameVideoFilter::OnClickAction()
{
  if (m_focusedItemIndex < m_shownItems.size())
  {
    const auto focusedItem =
        std::const_pointer_cast<const CFileItem>(m_shownItems[m_focusedItemIndex]);

    if (focusedItem)
    {
      if (focusedItem->GetProperty(PROPERTY_ACTION).asString() == ACTION_ADD)
      {
        OnAddFilter(focusedItem->GetLabel2());
        return true;
      }
    }

    // "Get more..." button has an empty string for the video filter
    if (focusedItem && focusedItem->GetProperty("game.videofilter").empty())
    {
      OnGetMore();
      return true;
    }

    if (focusedItem)
      ApplyVideoFilter(*focusedItem);
  }

  Close();
  return true;
}

bool CDialogGameVideoFilter::OnMenuAction()
{
  if (m_focusedItemIndex >= m_shownItems.size())
    return false;

  // Held here, as the game can close this dialog while an option's own is open
  const CFileItemPtr focusedItem = m_shownItems[m_focusedItemIndex];
  const CFileItem& item = *focusedItem;

  // The scaling methods, "Get more..." and the items that add filters have no options
  if (!item.HasProperty(PROPERTY_LIST_INDEX))
    return false;

  enum class Option
  {
    ADJUST,
    RENAME,
    DUPLICATE,
    SET_CATEGORY,
    RENAME_CATEGORY,
    REMOVE_CATEGORY,
    MOVE_UP,
    MOVE_DOWN,
    REMOVE,
  };

  CContextButtons buttons;
  buttons.Add(static_cast<int>(Option::ADJUST), 35489); // "Edit parameters"
  buttons.Add(static_cast<int>(Option::RENAME), 118); // "Rename"
  buttons.Add(static_cast<int>(Option::DUPLICATE), 19355); // "Duplicate"
  buttons.Add(static_cast<int>(Option::SET_CATEGORY), Localize(35499)); // "Set category"
  // "General" only labels the filters that have no category
  if (item.GetLabel2() != Localize(128)) // "General"
    buttons.Add(static_cast<int>(Option::RENAME_CATEGORY), 35492); // "Rename category"
  buttons.Add(static_cast<int>(Option::REMOVE_CATEGORY), 35493); // "Remove category"
  if (GetNeighbour(item, false))
    buttons.Add(static_cast<int>(Option::MOVE_UP), 13332); // "Move up"
  if (GetNeighbour(item, true))
    buttons.Add(static_cast<int>(Option::MOVE_DOWN), 13333); // "Move down"
  buttons.Add(static_cast<int>(Option::REMOVE), 15015); // "Remove"

  switch (CGUIDialogContextMenu::ShowAndGetChoice(buttons))
  {
    case static_cast<int>(Option::ADJUST):
      OnAdjust(item);
      break;
    case static_cast<int>(Option::RENAME):
      OnRename(item);
      break;
    case static_cast<int>(Option::DUPLICATE):
      OnDuplicate(item);
      break;
    case static_cast<int>(Option::SET_CATEGORY):
      OnSetCategory(item);
      break;
    case static_cast<int>(Option::RENAME_CATEGORY):
      OnRenameCategory(item.GetLabel2());
      break;
    case static_cast<int>(Option::REMOVE_CATEGORY):
      OnRemoveCategory(item.GetLabel2());
      break;
    case static_cast<int>(Option::MOVE_UP):
      OnMove(item, false);
      break;
    case static_cast<int>(Option::MOVE_DOWN):
      OnMove(item, true);
      break;
    case static_cast<int>(Option::REMOVE):
      OnRemove(item);
      break;
    default:
      break;
  }

  return true;
}

void CDialogGameVideoFilter::OnAdjust(const CFileItem& item)
{
  RETRO::CRenderVideoSettings videoSettings;
  videoSettings.SetVideoFilter(item.GetProperty("game.videofilter").asString());
  const std::string& presetPath = videoSettings.GetShaderPreset();

  std::optional<std::vector<SHADER::ShaderParameter>> parameters =
      CDialogGameShaderParameters::GetParameters(presetPath);
  if (!parameters)
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, item.GetLabel(),
                                          Localize(35496)); // "Couldn't load that filter"
    return;
  }
  if (parameters->empty())
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, item.GetLabel(),
                                          Localize(35490)); // "This filter has no parameters"
    return;
  }

  // The filter being adjusted is the one the game uses
  ApplyVideoFilter(item);

  auto* dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CDialogGameShaderParameters>(
          WINDOW_DIALOG_GAME_SHADER_PARAMETERS);
  if (dialog == nullptr)
    return;

  dialog->SetVideoFilter(item.GetLabel(), presetPath, std::move(*parameters));
  dialog->Open();

  std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  const auto index = item.GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  if (index >= entries.size())
    return;

  const std::string& copyPresetPath = dialog->GetCopyPresetPath();
  if (copyPresetPath.empty())
    return;

  // The adjusted copy of a filter that wasn't the player's own takes its place
  entries[index].path = m_videoFilterList.GetListPath(copyPresetPath);

  SaveVideoFilterList();
  RegenerateList();
}

void CDialogGameVideoFilter::OnAddFilter(const std::string& category)
{
  std::vector<CMediaSource> shares;

  // The browser starts in the add-on's presets, which include some it doesn't list
  std::string presetPath = m_videoFilterList.GetPresetsFolder();
  if (!presetPath.empty())
  {
    CMediaSource presets;
    presets.strName = PRESETS_ADDON_NAME;
    ADDON::AddonPtr addon;
    if (CServiceBroker::GetAddonMgr().GetAddon(PRESETS_ADDON_NAME, addon,
                                               ADDON::OnlyEnabled::CHOICE_YES))
      presets.strName = addon->Name();
    presets.strPath = presetPath;
    presets.m_iDriveType = SourceType::LOCAL;
    shares.emplace_back(std::move(presets));
  }

  const std::vector<CMediaSource>& sources =
      CMediaSourceSettings::GetInstance().GetSources(KODI::MEDIA::MediaSection::FILES);
  shares.insert(shares.end(), sources.begin(), sources.end());
  CServiceBroker::GetMediaManager().GetLocalDrives(shares);
  CServiceBroker::GetMediaManager().GetNetworkLocations(shares);

  if (!CGUIDialogFileBrowser::ShowAndGetFile(shares, PRESET_MASK,
                                             Localize(35498), // "Choose a filter"
                                             presetPath))
    return;

  if (!CDialogGameShaderParameters::GetParameters(presetPath))
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error,
                                          URIUtils::GetFileName(presetPath),
                                          Localize(35496)); // "Couldn't load that filter"
    return;
  }

  std::string name = URIUtils::ReplaceExtension(URIUtils::GetFileName(presetPath), "");
  if (!CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Localize(551)}, // "Name"
                                            false))
    return;

  StringUtils::Trim(name);
  if (name.empty())
    return;

  VideoFilterEntry entry{m_videoFilterList.GetListPath(presetPath), std::move(name), {}};
  const std::string videoFilter = m_videoFilterList.GetPresetPath(entry);
  AddToCategory(m_videoFilterList.GetEntries(), std::move(entry), category);

  if (SaveVideoFilterList())
  {
    // The game shows the filter that was added
    ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();
    gameSettings.SetVideoFilter(videoFilter);
    gameSettings.NotifyObservers(ObservableMessageSettingsChanged);
  }

  RegenerateList();
}

void CDialogGameVideoFilter::OnRename(const CFileItem& item)
{
  std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  const auto index = item.GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  if (index >= entries.size())
    return;

  std::string name = item.GetLabel();
  if (!CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Localize(118)}, // "Rename"
                                            false))
    return;

  StringUtils::Trim(name);
  if (name.empty() || name == item.GetLabel())
    return;

  entries[index].name = std::move(name);
  SaveVideoFilterList();
  RegenerateList();
}

void CDialogGameVideoFilter::OnDuplicate(const CFileItem& item)
{
  std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  const auto index = item.GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  if (index >= entries.size())
    return;

  std::string name;
  unsigned int number = 2;
  do
    name = StringUtils::Format("{} {}", item.GetLabel(), number++);
  while (std::ranges::any_of(entries, [&name](const VideoFilterEntry& entry)
                             { return entry.name == name; }));

  if (!CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Localize(551)}, // "Name"
                                            false))
    return;

  StringUtils::Trim(name);
  if (name.empty())
    return;

  const std::string sourcePresetPath = item.GetProperty("game.videofilter").asString();
  const std::string presetPath = CVideoFilterList::MakePresetPath(name, sourcePresetPath);
  if (!CVideoFilterList::CopyPreset(presetPath, sourcePresetPath))
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, item.GetLabel(),
                                          Localize(35495)); // "Couldn't save the filter"
    return;
  }

  VideoFilterEntry entry{m_videoFilterList.GetListPath(presetPath), std::move(name),
                         entries[index].category};
  entries.insert(entries.begin() + index + 1, std::move(entry));

  if (SaveVideoFilterList())
  {
    ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();
    gameSettings.SetVideoFilter(presetPath);
    gameSettings.NotifyObservers(ObservableMessageSettingsChanged);
  }

  RegenerateList();
}

void CDialogGameVideoFilter::OnSetCategory(const CFileItem& item)
{
  std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  const auto index = item.GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  if (index >= entries.size())
    return;

  std::vector<std::string> categories = GetFilterCategories();
  std::erase(categories, item.GetLabel2());

  CContextButtons buttons;
  for (size_t i = 0; i < categories.size(); ++i)
    buttons.Add(static_cast<unsigned int>(i), categories[i]);
  buttons.Add(static_cast<unsigned int>(categories.size()),
              Localize(35500)); // "Create new category"

  const int choice = CGUIDialogContextMenu::ShowAndGetChoice(buttons);
  if (choice < 0)
    return;

  std::string category;
  if (static_cast<size_t>(choice) < categories.size())
  {
    category = categories[choice];
  }
  else
  {
    if (!CGUIKeyboardFactory::ShowAndGetInput(category, CVariant{Localize(21866)}, // "Category"
                                              false))
      return;

    StringUtils::Trim(category);
    if (category.empty())
      return;
  }

  VideoFilterEntry entry = std::move(entries[index]);
  entries.erase(entries.begin() + index);
  AddToCategory(entries, std::move(entry), category);

  SaveVideoFilterList();
  RegenerateList();
}

void CDialogGameVideoFilter::OnMove(const CFileItem& item, bool forward)
{
  const CFileItemPtr neighbour = GetNeighbour(item, forward);
  if (!neighbour)
    return;

  std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  const auto index = item.GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  const auto neighbourIndex = neighbour->GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  if (index >= entries.size() || neighbourIndex >= entries.size())
    return;

  std::swap(entries[index], entries[neighbourIndex]);
  SaveVideoFilterList();
  RegenerateList();
}

void CDialogGameVideoFilter::OnRemove(const CFileItem& item)
{
  std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  const auto index = item.GetProperty(PROPERTY_LIST_INDEX).asUnsignedInteger();
  if (index >= entries.size())
    return;

  if (!CGUIDialogYesNo::ShowAndGetInput(
          CVariant{15015}, // "Remove"
          CVariant{StringUtils::Format(Localize(35494), item.GetLabel())})) // "Remove {0:s}?"
    return;

  const std::string presetPath = item.GetProperty("game.videofilter").asString();
  entries.erase(entries.begin() + index);

  if (SaveVideoFilterList())
    OnPresetsRemoved({presetPath});

  RegenerateList();
}

void CDialogGameVideoFilter::OnRenameCategory(const std::string& category)
{
  std::string name = category;
  if (!CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Localize(35492)}, // "Rename category"
                                            false))
    return;

  StringUtils::Trim(name);
  if (name.empty() || name == category)
    return;

  for (VideoFilterEntry& entry : m_videoFilterList.GetEntries())
  {
    if (GetCategoryLabel(entry) == category)
      entry.category = name == Localize(128) ? "" : name; // "General"
  }

  SaveVideoFilterList();
  RegenerateList();
}

void CDialogGameVideoFilter::OnRemoveCategory(const std::string& category)
{
  // "This removes the category {0:s} and all its filters."
  const std::string text = StringUtils::Format(Localize(35501), category);
  if (!CGUIDialogYesNo::ShowAndGetInput(CVariant{750}, // "Are you sure?"
                                        CVariant{text}))
    return;

  std::vector<std::string> presetPaths;
  std::erase_if(m_videoFilterList.GetEntries(),
                [this, &category, &presetPaths](const VideoFilterEntry& entry)
                {
                  if (GetCategoryLabel(entry) != category)
                    return false;

                  presetPaths.emplace_back(m_videoFilterList.GetPresetPath(entry));
                  return true;
                });

  if (SaveVideoFilterList())
    OnPresetsRemoved(presetPaths);

  RegenerateList();
}

void CDialogGameVideoFilter::OnPresetsRemoved(const std::vector<std::string>& presetPaths)
{
  const std::vector<VideoFilterEntry>& entries = m_videoFilterList.GetEntries();
  ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();

  for (const std::string& presetPath : presetPaths)
  {
    if (std::ranges::any_of(entries, [this, &presetPath](const VideoFilterEntry& entry)
                            { return m_videoFilterList.GetPresetPath(entry) == presetPath; }))
      continue;

    // A saved preset goes with the last filter that uses it. Another one can be
    // saved under its name later.
    if (CVideoFilterList::IsSavedPreset(presetPath))
    {
      XFILE::CFile::Delete(presetPath);
      gameSettings.ReloadVideoFilter();
    }

    // The game goes back to the default filter
    if (gameSettings.VideoFilter() == presetPath)
      gameSettings.SetVideoFilter("");
  }

  gameSettings.NotifyObservers(ObservableMessageSettingsChanged);
}

CFileItemPtr CDialogGameVideoFilter::GetNeighbour(const CFileItem& item, bool forward) const
{
  const int count = m_items.Size();
  int index = 0;
  while (index < count && m_items[index].get() != &item)
    ++index;

  if (index == count)
    return {};

  const int step = forward ? 1 : -1;
  for (int i = index + step; i >= 0 && i < count; i += step)
  {
    const CFileItemPtr other = m_items[i];
    if (other->HasProperty(PROPERTY_LIST_INDEX) && other->GetLabel2() == item.GetLabel2())
      return other;
  }

  return {};
}

void CDialogGameVideoFilter::RegenerateList()
{
  m_regenerateList = true;
  RefreshList();
}

bool CDialogGameVideoFilter::SaveVideoFilterList()
{
  if (m_videoFilterList.Save())
    return true;

  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error,
                                        Localize(35225), // "Video filter"
                                        Localize(35495)); // "Couldn't save the filter"
  return false;
}

void CDialogGameVideoFilter::RefreshList()
{
  // Re-generate the items in case the shader preset add-on was installed
  if (m_regenerateList)
  {
    m_regenerateList = false;
    PreInit();
    BindCategories();
  }

  // Call ancestor
  m_refreshingList = true;
  CDialogGameVideoSelect::RefreshList();
  m_refreshingList = false;
}

std::string CDialogGameVideoFilter::GetLocalizedString(uint32_t code)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetAddonString(
      PRESETS_ADDON_NAME, code);
}

void CDialogGameVideoFilter::OnGetMore()
{
  const std::shared_ptr<CJobManager> jobManager = CServiceBroker::GetJobManager();
  if (!jobManager)
    return;

  jobManager->Submit(
      [this]()
      {
        using namespace ADDON;

        CAddonMgr& addonManager = CServiceBroker::GetAddonMgr();

        bool success = false;
        if (addonManager.IsAddonDisabled(PRESETS_ADDON_NAME))
        {
          success = addonManager.EnableAddon(PRESETS_ADDON_NAME);
        }
        else if (!addonManager.IsAddonInstalled(PRESETS_ADDON_NAME))
        {
          AddonPtr addon;
          success = CAddonInstaller::GetInstance().InstallModal(PRESETS_ADDON_NAME, addon,
                                                                InstallModalPrompt::CHOICE_NO);
        }

        if (success)
          OnGetMoreComplete();
      });
}

void CDialogGameVideoFilter::OnGetMoreComplete()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  if (gui == nullptr)
    return;

  // Shader preset add-ons are loaded async, so wait until the new
  // add-on is fully loaded. Bail after a reasonable timeout to avoid
  // waiting indefinitely.
  XbmcThreads::EndTime<> timeout(5s);
  while (!CServiceBroker::GetGameServices().VideoShaders().HasAddons() && !timeout.IsTimePast())
  {
    // Should take on the order of 100-200ms
    KODI::TIME::Sleep(50ms);
  }

  if (timeout.IsTimePast())
    CLog::Log(LOGERROR, "Timed out waiting for shader presets to load");

  if (CServiceBroker::GetGameServices().VideoShaders().HasAddons())
  {
    // Indicate that the new presets should be loaded
    m_regenerateList = true;

    // Send the GUI message to reload the list
    CGUIMessage msg(GUI_MSG_REFRESH_LIST, GetID(), CONTROL_VIDEO_THUMBS);
    gui->GetWindowManager().SendThreadMessage(msg, GetID());
  }
}
