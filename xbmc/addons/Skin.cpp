/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Skin.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "addons/addoninfo/AddonType.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/Directory.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "threads/Timer.h"
#include "utils/AspectRatioVocabulary.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <fmt/format.h>

using namespace XFILE;
using namespace KODI::MESSAGING;
using namespace std::chrono_literals;

using KODI::MESSAGING::HELPERS::DialogResponse;

namespace
{
constexpr const char* XML_SETTINGS = "settings";
constexpr const char* XML_SETTING = "setting";
constexpr const char* XML_ATTR_TYPE = "type";
constexpr const char* XML_ATTR_NAME = "name";
constexpr const char* XML_ATTR_ID = "id";

constexpr auto DELAY = 500ms;

} // unnamed namespace

namespace ADDON
{

class CSkinSettingUpdateHandler : private ITimerCallback
{
public:
  explicit CSkinSettingUpdateHandler(CAddon& addon) : m_addon(addon), m_timer(this) {}
  ~CSkinSettingUpdateHandler() override = default;

  void OnTimeout() override;
  void TriggerSave();
private:
  CAddon &m_addon;
  CTimer m_timer;
  CCriticalSection m_critical;
};

bool CSkinSetting::Serialize(TiXmlElement* parent) const
{
  if (parent == nullptr)
    return false;

  TiXmlElement setting(XML_SETTING);
  setting.SetAttribute(XML_ATTR_ID, name.c_str());
  setting.SetAttribute(XML_ATTR_TYPE, GetType());

  if (!SerializeSetting(&setting))
    return false;

  parent->InsertEndChild(setting);

  return true;
}

bool CSkinSetting::Deserialize(const TiXmlElement* element)
{
  if (element == nullptr)
    return false;

  name = XMLUtils::GetAttribute(element, XML_ATTR_ID);

  // backwards compatibility for guisettings.xml
  if (name.empty())
    name = XMLUtils::GetAttribute(element, XML_ATTR_NAME);

  return true;
}

bool CSkinSettingString::Deserialize(const TiXmlElement* element)
{
  value.clear();

  if (!CSkinSetting::Deserialize(element))
    return false;

  if (element->FirstChild() != nullptr)
    value = element->FirstChild()->Value();

  return true;
}

bool CSkinSettingString::SerializeSetting(TiXmlElement* element) const
{
  if (element == nullptr)
    return false;

  TiXmlText xmlValue(value);
  element->InsertEndChild(xmlValue);

  return true;
}

bool CSkinSettingBool::Deserialize(const TiXmlElement* element)
{
  value = false;

  if (!CSkinSetting::Deserialize(element))
    return false;

  if (element->FirstChild() != nullptr)
    value = StringUtils::EqualsNoCase(element->FirstChild()->ValueStr(), "true");

  return true;
}

bool CSkinSettingBool::SerializeSetting(TiXmlElement* element) const
{
  if (element == nullptr)
    return false;

  TiXmlText xmlValue(value ? "true" : "false");
  element->InsertEndChild(xmlValue);

  return true;
}

//! \brief The ratio a layout's aspect attribute declares; zero when nothing usable is stated.
static float ParseDeclaredAspect(const std::string& strAspect)
{
  float aspect = 0;

  if (strAspect.find(':') != std::string::npos)
  {
    const std::vector<std::string> fracs = StringUtils::Split(strAspect, ':');
    if (fracs.size() == 2)
    {
      const float w = StringUtils::ToFloat(fracs[0]);
      const float h = StringUtils::ToFloat(fracs[1]);
      if (h > 0.0f)
        aspect = w / h;
    }
  }
  else if (!strAspect.empty())
  {
    aspect = StringUtils::ToFloat(strAspect);

    const float canonical = KODI::UTILS::CAspectRatioVocabulary::RatioForKey(
        KODI::UTILS::CAspectRatioVocabulary::Key(aspect));
    if (canonical > 0.0f)
      aspect = canonical;
  }

  return aspect > 0.0f ? aspect : 0.0f;
}

CSkinInfo::CSkinInfo(const AddonInfoPtr& addonInfo,
                     const RESOLUTION_INFO& resolution /* = RESOLUTION_INFO() */)
  : CAddon(addonInfo, AddonType::SKIN),
    m_defaultRes(resolution),
    m_effectsSlowDown(1.f),
    m_debugging(false)
{
  m_settingsUpdateHandler = std::make_unique<CSkinSettingUpdateHandler>(*this);
}

CSkinInfo::CSkinInfo(const AddonInfoPtr& addonInfo) : CAddon(addonInfo, AddonType::SKIN)
{
  for (const auto& [name, values] : Type(AddonType::SKIN)->GetValues())
  {
    if (name == "surround")
    {
      m_surroundColour = values.GetValue("surround@colour").asString();
      m_surroundImage = values.GetValue("surround@image").asString();
      continue;
    }

    if (name != "res")
      continue;

    const int width = values.GetValue("res@width").asInteger();
    const int height = values.GetValue("res@height").asInteger();
    const bool defRes = values.GetValue("res@default").asBoolean();
    const std::string folder = values.GetValue("res@folder").asString();
    const std::string strAspect = values.GetValue("res@aspect").asString();
    const float aspect = ParseDeclaredAspect(strAspect);

    if (width > 0 && height > 0)
    {
      RESOLUTION_INFO res(width, height, aspect, folder);
      res.strId = strAspect; // for skin usage, store aspect string in strId
      if (defRes)
        m_defaultRes = res;
      m_resolutions.emplace_back(std::move(res));
    }
  }

  m_effectsSlowDown = Type(AddonType::SKIN)->GetValue("@effectslowdown").asFloat();
  if (m_effectsSlowDown == 0.0f)
    m_effectsSlowDown = 1.f;

  m_debugging = Type(AddonType::SKIN)->GetValue("@debugging").asBoolean();

  m_settingsUpdateHandler = std::make_unique<CSkinSettingUpdateHandler>(*this);
  LoadStartupWindows(addonInfo);
}

CSkinInfo::~CSkinInfo() = default;

struct closestRes
{
  explicit closestRes(const RESOLUTION_INFO &target) : m_target(target) { };
  bool operator()(const RESOLUTION_INFO& i, const RESOLUTION_INFO& j) const
  {
    float diff = std::fabs(i.DisplayRatio() - m_target.DisplayRatio()) -
                 std::fabs(j.DisplayRatio() - m_target.DisplayRatio());
    if (diff < 0)
      return true;
    if (diff > 0)
      return false;
    diff = std::fabs(static_cast<float>(i.iHeight - m_target.iHeight)) -
           std::fabs(static_cast<float>(j.iHeight - m_target.iHeight));
    if (diff < 0)
      return true;
    if (diff > 0)
      return false;
    return std::fabs(static_cast<float>(i.iWidth - m_target.iWidth)) <
           std::fabs(static_cast<float>(j.iWidth - m_target.iWidth));
  }
  RESOLUTION_INFO m_target;
};

void CSkinInfo::Start()
{
  if (!LoadUserSettings())
    CLog::Log(LOGWARNING, "CSkinInfo: failed to load skin settings");

  for (const RESOLUTION_INFO& res : m_resolutions)
  {
    const std::string& declared = res.strId;
    if (declared.empty())
      continue;

    const float aspect = ParseDeclaredAspect(declared);
    if (aspect <= 0.0f)
      CLog::Log(LOGDEBUG, "Skin {}: aspect \"{}\" is not a ratio", ID(), declared);
    else if (m_debugging && declared.find(':') != std::string::npos)
      CLog::Log(LOGDEBUG, "Skin {}: aspect \"{}\" is a fraction, use \"{:.2f}\"", ID(), declared,
                aspect);
  }

  if (m_resolutions.empty())
  { // try falling back to whatever resolutions exist in the directory
    CFileItemList items;
    CDirectory::GetDirectory(Path(), items, "", DIR_FLAG_NO_FILE_DIRS);
    for (int i = 0; i < items.Size(); i++)
    {
      RESOLUTION_INFO res;
      if (items[i]->IsFolder() && TranslateResolution(items[i]->GetLabel(), res))
        m_resolutions.emplace_back(std::move(res));
    }
  }

  if (!m_resolutions.empty())
  {
    const RESOLUTION_INFO target =
        CServiceBroker::GetWinSystem()->GetGfxContext().GetRasterResInfo();
    const auto res = std::ranges::min_element(m_resolutions, closestRes(target));
    m_currentAspect = res->strId;
    m_currentResolution = std::ranges::distance(m_resolutions.begin(), res);
  }
}

bool CSkinInfo::IsResolutionChanged() const
{
  if (m_resolutions.empty())
    return false;

  // compare the entry, resolutions found in the skin directory have no aspect string
  const RESOLUTION_INFO target = CServiceBroker::GetWinSystem()->GetGfxContext().GetRasterResInfo();
  return std::ranges::distance(m_resolutions.begin(),
                               std::ranges::min_element(m_resolutions, closestRes(target))) !=
         m_currentResolution;
}

std::string CSkinInfo::GetSkinPath(const std::string& strFile,
                                   RESOLUTION_INFO* res,
                                   std::string_view strBaseDir /* = "" */) const
{
  if (m_resolutions.empty())
    return ""; // invalid skin

  std::string strPathToUse = Path();
  if (!strBaseDir.empty())
    strPathToUse = strBaseDir;

  // if the caller doesn't care about the resolution just use a temporary
  RESOLUTION_INFO tempRes;
  if (!res)
    res = &tempRes;

  const RESOLUTION_INFO target = CServiceBroker::GetWinSystem()->GetGfxContext().GetRasterResInfo();
  *res = *std::ranges::min_element(m_resolutions, closestRes(target));

  std::string strPath = URIUtils::AddFileToFolder(strPathToUse, res->strMode, strFile);
  if (CFileUtils::Exists(strPath))
    return strPath;

  // use the default resolution
  *res = m_defaultRes;

  return URIUtils::AddFileToFolder(strPathToUse, res->strMode, strFile);
}

bool CSkinInfo::HasSkinFile(const std::string &strFile) const
{
  return CFileUtils::Exists(GetSkinPath(strFile));
}

void CSkinInfo::LoadIncludes()
{
  std::string includesPath =
      CSpecialProtocol::TranslatePathConvertCase(GetSkinPath("Includes.xml"));
  CLog::Log(LOGINFO, "Loading skin includes from {}", includesPath);
  m_includes.Clear();
  m_includes.Load(includesPath);
}

void CSkinInfo::LoadTimers()
{
  m_skinTimerManager =
      std::make_unique<CSkinTimerManager>(CServiceBroker::GetGUI()->GetInfoManager());
  const std::string timersPath =
      CSpecialProtocol::TranslatePathConvertCase(GetSkinPath("Timers.xml"));
  CLog::LogF(LOGINFO, "Trying to load skin timers from {}", timersPath);
  m_skinTimerManager->LoadTimers(timersPath);
}

void CSkinInfo::ProcessTimers() const
{
  m_skinTimerManager->Process();
}
void CSkinInfo::ResolveIncludes(tinyxml2::XMLElement* node,
                                std::map<INFO::InfoPtr, bool>* xmlIncludeConditions /* = nullptr */)
{
  if(xmlIncludeConditions)
    xmlIncludeConditions->clear();

  m_includes.Resolve(node, xmlIncludeConditions);
}

int CSkinInfo::GetStartWindow() const
{
  int windowID = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_LOOKANDFEEL_STARTUPWINDOW);
  assert(m_startupWindows.size());
  for (const auto& window : m_startupWindows)
  {
    if (windowID == window.m_id)
      return windowID;
  }
  // return our first one
  return m_startupWindows[0].m_id;
}

bool CSkinInfo::LoadStartupWindows(const AddonInfoPtr& /*addonInfo*/)
{
  m_startupWindows.clear();
  m_startupWindows.emplace_back(WINDOW_HOME, "513");
  m_startupWindows.emplace_back(WINDOW_TV_CHANNELS, "19180");
  m_startupWindows.emplace_back(WINDOW_TV_GUIDE, "19273");
  m_startupWindows.emplace_back(WINDOW_RADIO_CHANNELS, "19183");
  m_startupWindows.emplace_back(WINDOW_RADIO_GUIDE, "19274");
  m_startupWindows.emplace_back(WINDOW_PROGRAMS, "0");
  m_startupWindows.emplace_back(WINDOW_PICTURES, "1");
  m_startupWindows.emplace_back(WINDOW_MUSIC_NAV, "2");
  m_startupWindows.emplace_back(WINDOW_VIDEO_NAV, "3");
  m_startupWindows.emplace_back(WINDOW_FILES, "7");
  m_startupWindows.emplace_back(WINDOW_SETTINGS_MENU, "5");
  m_startupWindows.emplace_back(WINDOW_WEATHER, "8");
  m_startupWindows.emplace_back(WINDOW_FAVOURITES, "1036");
  return true;
}

void CSkinInfo::GetSkinPaths(std::vector<std::string> &paths) const
{
  RESOLUTION_INFO res;
  GetSkinPath("Home.xml", &res);
  if (!res.strMode.empty())
    paths.push_back(URIUtils::AddFileToFolder(Path(), res.strMode));
  if (res.strMode != m_defaultRes.strMode)
    paths.push_back(URIUtils::AddFileToFolder(Path(), m_defaultRes.strMode));
}

bool CSkinInfo::TranslateResolution(const std::string &name, RESOLUTION_INFO &res)
{
  std::string lower(name); StringUtils::ToLower(lower);
  if (lower == "pal")
    res = RESOLUTION_INFO(720, 576, 4.0f/3, "pal");
  else if (lower == "pal16x9")
    res = RESOLUTION_INFO(720, 576, 16.0f/9, "pal16x9");
  else if (lower == "ntsc")
    res = RESOLUTION_INFO(720, 480, 4.0f/3, "ntsc");
  else if (lower == "ntsc16x9")
    res = RESOLUTION_INFO(720, 480, 16.0f/9, "ntsc16x9");
  else if (lower == "720p")
    res = RESOLUTION_INFO(1280, 720, 0, "720p");
  else if (lower == "1080i")
    res = RESOLUTION_INFO(1920, 1080, 0, "1080i");
  else
    return false;
  return true;
}

int CSkinInfo::GetFirstWindow() const
{
  int startWindow = GetStartWindow();
  if (HasSkinFile("Startup.xml"))
    startWindow = WINDOW_STARTUP_ANIM;
  return startWindow;
}

bool CSkinInfo::IsInUse() const
{
  // Could extend this to prompt for reverting to the standard skin perhaps
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN) == ID();
}

const INFO::CSkinVariableString* CSkinInfo::CreateSkinVariable(const std::string& name, int context)
{
  return m_includes.CreateSkinVariable(name, context);
}

std::string CSkinInfo::LookupSkinMap(std::string_view mapName, std::string_view key) const
{
  return m_includes.LookupSkinMap(mapName, key);
}

void CSkinInfo::OnPreInstall()
{
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  const bool skinLoaded = static_cast<bool>(skin);
  if (skinLoaded && IsInUse())
  {
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::GUIEvent{ANNOUNCEMENT::EVENT::GUI::SkinUnloading{}});
    CServiceBroker::GetAppMessenger()->SendMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                               "UnloadSkin");
  }
}

void CSkinInfo::OnPostInstall(bool update, bool modal)
{
  if (CServiceBroker::GetGUI()->GetSkinInfo() == nullptr)
  {
    // During migration the main thread is waiting for us and will load the configured skin itself.
    if (!CServiceBroker::IsServiceManagerUp())
      return;

    CServiceBroker::GetAppMessenger()->SendMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                               fmt::format("LoadSkin({})", ID()));
    if (CServiceBroker::GetGUI()->GetSkinInfo())
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::GUIEvent{ANNOUNCEMENT::EVENT::GUI::SkinLoaded{}});
    else
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::GUIEvent{ANNOUNCEMENT::EVENT::GUI::SkinLoadFailed{}});
    return;
  }

  if (IsInUse() || (!update && !modal &&
                    HELPERS::ShowYesNoDialogText(CVariant{Name()}, CVariant{24099}) ==
                        DialogResponse::CHOICE_YES))
  {
    CGUIDialogKaiToast *toast = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogKaiToast>(WINDOW_DIALOG_KAI_TOAST);
    if (toast)
    {
      toast->ResetTimer();
      toast->Close(true);
    }
    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN) == ID())
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                                 "ReloadSkin");
    else
      CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(CSettings::SETTING_LOOKANDFEEL_SKIN, ID());
  }
}

void CSkinInfo::Unload()
{
  m_skinTimerManager->Stop();
}

bool CSkinInfo::TimerIsRunning(const std::string& timer) const
{
  return m_skinTimerManager->TimerIsRunning(timer);
}

float CSkinInfo::GetTimerElapsedSeconds(const std::string& timer) const
{
  return m_skinTimerManager->GetTimerElapsedSeconds(timer);
}

void CSkinInfo::TimerStart(const std::string& timer) const
{
  m_skinTimerManager->TimerStart(timer);
}

void CSkinInfo::TimerStop(const std::string& timer) const
{
  m_skinTimerManager->TimerStop(timer);
}

void CSkinInfo::SettingOptionsSkinColorsFiller(const SettingConstPtr& setting,
                                               std::vector<StringSettingOption>& list,
                                               std::string& current)
{
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (!skin)
    return;

  std::string settingValue = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
  // Remove the .xml extension from the Themes
  if (URIUtils::HasExtension(settingValue, ".xml"))
    URIUtils::RemoveExtension(settingValue);
  current = "SKINDEFAULT";

  // There is a default theme (just defaults.xml)
  // any other *.xml files are additional color themes on top of this one.

  // add the default label
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(15109),
                    "SKINDEFAULT"); // the standard defaults.xml will be used!

  // Search for colors in the Current skin!
  std::vector<std::string> vecColors;
  std::string strPath = URIUtils::AddFileToFolder(skin->Path(), "colors");

  CFileItemList items;
  CDirectory::GetDirectory(CSpecialProtocol::TranslatePathConvertCase(strPath), items, ".xml", DIR_FLAG_DEFAULTS);
  // Search for Themes in the Current skin!
  for (int i = 0; i < items.Size(); ++i)
  {
    CFileItemPtr pItem = items[i];
    if (!pItem->IsFolder() && !StringUtils::EqualsNoCase(pItem->GetLabel(), "defaults.xml"))
    { // not the default one
      vecColors.push_back(pItem->GetLabel().substr(0, pItem->GetLabel().size() - 4));
    }
  }
  std::ranges::sort(vecColors, sortstringbyname());
  for (const auto& color : vecColors)
    list.emplace_back(color, color);

  // try to find the best matching value
  for (const auto& elem : list)
  {
    if (StringUtils::EqualsNoCase(elem.value, settingValue))
      current = settingValue;
  }
}

namespace
{
void GetFontsetsFromFile(const std::string& fontsetFilePath,
                         std::vector<StringSettingOption>& list,
                         const std::string& settingValue,
                         bool* currentValueSet)
{
  CXBMCTinyXML2 xmlDoc;
  if (xmlDoc.LoadFile(fontsetFilePath))
  {
    tinyxml2::XMLElement* rootElement = xmlDoc.RootElement();
    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    if (skin)
      skin->ResolveIncludes(rootElement);
    if (rootElement && (std::string_view{rootElement->Value()} == "fonts"))
    {
      const tinyxml2::XMLElement* fontsetElement = rootElement->FirstChildElement("fontset");
      while (fontsetElement)
      {
        const char* idAttr = fontsetElement->Attribute("id");
        const char* idLocAttr = fontsetElement->Attribute("idloc");
        if (idAttr)
        {
          if (idLocAttr)
            list.emplace_back(CGUIUtils::GetLocalizedString(std::atoi(idLocAttr)), idAttr);
          else
            list.emplace_back(idAttr, idAttr);

          if (StringUtils::EqualsNoCase(idAttr, settingValue))
            *currentValueSet = true;
        }
        fontsetElement = fontsetElement->NextSiblingElement("fontset");
      }
    }
  }
}
} // unnamed namespace

void CSkinInfo::SettingOptionsSkinFontsFiller(const SettingConstPtr& setting,
                                              std::vector<StringSettingOption>& list,
                                              std::string& current)
{
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (!skin)
    return;

  const std::string settingValue =
      std::static_pointer_cast<const CSettingString>(setting)->GetValue();
  bool currentValueSet = false;

  // Look for fontsets that are defined in the skin's Font.xml file
  const std::string fontsetFilePath = skin->GetSkinPath("Font.xml");
  GetFontsetsFromFile(fontsetFilePath, list, settingValue, &currentValueSet);

  // Look for additional fontsets that are defined in .xml files in the skin's fonts directory
  CFileItemList xmlFileItems;
  CDirectory::GetDirectory(CSpecialProtocol::TranslatePath("special://skin/fonts"), xmlFileItems,
                           ".xml", DIR_FLAG_DEFAULTS);
  for (int i = 0; i < xmlFileItems.Size(); i++)
    GetFontsetsFromFile(xmlFileItems[i]->GetPath(), list, settingValue, &currentValueSet);

  if (list.empty())
  { // Since no fontset is defined, there is no selection of a fontset, so disable the component
    CLog::LogF(LOGERROR, "No fontsets found");
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13278), "");
    current = "";
    currentValueSet = true;
  }

  if (!currentValueSet)
    current = list[0].value;
}

void CSkinInfo::SettingOptionsSkinThemesFiller(const SettingConstPtr& setting,
                                               std::vector<StringSettingOption>& list,
                                               std::string& current)
{
  // get the chosen theme and remove the extension from the current theme (backward compat)
  std::string settingValue = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
  URIUtils::RemoveExtension(settingValue);
  current = "SKINDEFAULT";

  // there is a default theme (just Textures.xbt)
  // any other *.xbt files are additional themes on top of this one.

  // add the default Label
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(15109),
                    "SKINDEFAULT"); // the standard Textures.xbt will be used

  // search for themes in the current skin!
  std::vector<std::string> vecTheme;
  CUtil::GetSkinThemes(vecTheme);

  // sort the themes for GUI and list them
  for (const auto& theme : vecTheme)
    list.emplace_back(theme, theme);

  // try to find the best matching value
  for (const auto& elem : list)
  {
    if (StringUtils::EqualsNoCase(elem.value, settingValue))
      current = settingValue;
  }
}

void CSkinInfo::SettingOptionsStartupWindowsFiller(const SettingConstPtr& setting,
                                                   std::vector<IntegerSettingOption>& list,
                                                   int& current)
{
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (!skin)
    return;

  int settingValue = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
  current = -1;

  const std::vector<CStartupWindow>& startupWindows = skin->GetStartupWindows();

  for (const auto& window : startupWindows)
  {
    std::string windowName = window.m_name;
    if (StringUtils::IsNaturalNumber(windowName))
      windowName = CGUIUtils::GetLocalizedString(std::atoi(windowName.c_str()));
    const int windowID = window.m_id;

    list.emplace_back(windowName, windowID);

    if (settingValue == windowID)
      current = settingValue;
  }

  // if the current value hasn't been properly set, set it to the first window in the list
  if (current < 0)
    current = list[0].value;
}

void CSkinInfo::ToggleDebug()
{
  m_debugging = !m_debugging;
}

int CSkinInfo::TranslateString(const std::string &setting)
{
  std::unique_lock lock(m_settingsCritical);
  // run through and see if we have this setting
  for (const auto& [id, settingstring] : m_strings)
  {
    if (StringUtils::EqualsNoCase(setting, settingstring->name))
      return id;
  }

  // didn't find it - insert it
  auto skinString = std::make_shared<CSkinSettingString>();
  skinString->name = setting;

  const auto number = static_cast<int>(m_bools.size() + m_strings.size());
  m_strings.try_emplace(number, skinString);

  return number;
}

int CSkinInfo::GetInt(int setting) const
{
  const std::string settingValue = GetString(setting);
  if (settingValue.empty())
  {
    return -1;
  }
  int settingValueInt{-1};
  std::from_chars(settingValue.data(), settingValue.data() + settingValue.size(), settingValueInt);
  return settingValueInt;
}

std::string CSkinInfo::GetString(int setting) const
{
  std::unique_lock lock(m_settingsCritical);
  const auto& it = m_strings.find(setting);
  if (it != m_strings.end())
    return it->second->value;

  return {};
}

void CSkinInfo::SetString(int setting, std::string_view label)
{
  std::unique_lock lock(m_settingsCritical);
  auto&& it = m_strings.find(setting);
  if (it != m_strings.end())
  {
    it->second->value = label;
    lock.unlock();
    m_settingsUpdateHandler->TriggerSave();
    return;
  }

  CLog::LogF(LOGFATAL, "Unknown setting ({}) requested", setting);
  assert(false);
}

int CSkinInfo::TranslateBool(const std::string &setting)
{
  std::unique_lock lock(m_settingsCritical);
  // run through and see if we have this setting
  for (const auto& [id, settingbool] : m_bools)
  {
    if (StringUtils::EqualsNoCase(setting, settingbool->name))
      return id;
  }

  // didn't find it - insert it
  auto skinBool = std::make_shared<CSkinSettingBool>();
  skinBool->name = setting;

  const auto number = static_cast<int>(m_bools.size() + m_strings.size());
  m_bools.try_emplace(number, skinBool);
  lock.unlock();
  m_settingsUpdateHandler->TriggerSave();

  return number;
}

bool CSkinInfo::GetBool(int setting) const
{
  std::unique_lock lock(m_settingsCritical);
  const auto& it = m_bools.find(setting);
  if (it != m_bools.end())
    return it->second->value;

  // default is to return false
  return false;
}

void CSkinInfo::SetBool(int setting, bool set)
{
  std::unique_lock lock(m_settingsCritical);
  auto&& it = m_bools.find(setting);
  if (it != m_bools.end())
  {
    it->second->value = set;
    lock.unlock();
    m_settingsUpdateHandler->TriggerSave();
    return;
  }

  CLog::LogF(LOGFATAL, "Unknown setting ({}) requested", setting);
  assert(false);
}

std::set<CSkinSettingPtr> CSkinInfo::GetSkinSettings() const
{
  std::unique_lock lock(m_settingsCritical);
  std::set<CSkinSettingPtr> settings;

  for (const auto& [_, skinsetting] : m_settings)
    settings.insert(skinsetting);

  return settings;
}

CSkinSettingPtr CSkinInfo::GetSkinSetting(const std::string& settingId)
{
  std::unique_lock lock(m_settingsCritical);
  const auto& it = m_settings.find(settingId);
  if (it != m_settings.end())
    return it->second;

  return nullptr;
}

std::shared_ptr<const CSkinSetting> CSkinInfo::GetSkinSetting(const std::string& settingId) const
{
  std::unique_lock lock(m_settingsCritical);
  const auto& it = m_settings.find(settingId);
  if (it != m_settings.end())
    return it->second;

  return nullptr;
}

void CSkinInfo::Reset(const std::string &setting)
{
  std::unique_lock lock(m_settingsCritical);
  // run through and see if we have this setting as a string
  for (const auto& [_, settingstring] : m_strings)
  {
    if (StringUtils::EqualsNoCase(setting, settingstring->name))
    {
      settingstring->value.clear();
      lock.unlock();
      m_settingsUpdateHandler->TriggerSave();
      return;
    }
  }

  // and now check for the skin bool
  for (const auto& [_, settingbool] : m_bools)
  {
    if (StringUtils::EqualsNoCase(setting, settingbool->name))
    {
      settingbool->value = false;
      lock.unlock();
      m_settingsUpdateHandler->TriggerSave();
      return;
    }
  }
}

void CSkinInfo::Reset()
{
  std::unique_lock lock(m_settingsCritical);
  // clear all the settings and strings from this skin.
  for (const auto& [_, settingbool] : m_bools)
    settingbool->value = false;

  for (const auto& [_, settingstring] : m_strings)
    settingstring->value.clear();

  lock.unlock();
  m_settingsUpdateHandler->TriggerSave();
}

std::set<CSkinSettingPtr> CSkinInfo::ParseSettings(const TiXmlElement* rootElement)
{
  std::set<CSkinSettingPtr> settings;
  if (rootElement == nullptr)
    return settings;

  const TiXmlElement *settingElement = rootElement->FirstChildElement(XML_SETTING);
  while (settingElement != nullptr)
  {
    CSkinSettingPtr setting = ParseSetting(settingElement);
    if (setting != nullptr)
      settings.insert(setting);

    settingElement = settingElement->NextSiblingElement(XML_SETTING);
  }

  return settings;
}

CSkinSettingPtr CSkinInfo::ParseSetting(const TiXmlElement* element)
{
  if (element == nullptr)
    return CSkinSettingPtr();

  std::string settingType = XMLUtils::GetAttribute(element, XML_ATTR_TYPE);
  CSkinSettingPtr setting;
  if (settingType == "string")
    setting = std::make_shared<CSkinSettingString>();
  else if (settingType == "bool")
    setting = std::make_shared<CSkinSettingBool>();

  if (setting)
    setting->Deserialize(element);

  return setting;
}

bool CSkinInfo::SettingsLoaded(AddonInstanceId id /* = ADDON_SETTINGS_ID */) const
{
  if (id != ADDON_SETTINGS_ID)
    return false;

  std::unique_lock lock(m_settingsCritical);
  return !m_strings.empty() || !m_bools.empty();
}

bool CSkinInfo::SettingsFromXML(const CXBMCTinyXML& doc,
                                bool loadDefaults,
                                AddonInstanceId id /* = ADDON_SETTINGS_ID */)
{
  const TiXmlElement *rootElement = doc.RootElement();
  if (rootElement == nullptr || rootElement->ValueStr().compare(XML_SETTINGS) != 0)
  {
    CLog::Log(LOGWARNING, "CSkinInfo: no <settings> tag found");
    return false;
  }

  std::unique_lock lock(m_settingsCritical);
  m_settings.clear();
  m_strings.clear();
  m_bools.clear();

  int number = 0;
  std::set<CSkinSettingPtr> settings = ParseSettings(rootElement);
  for (const auto& setting : settings)
  {
    if (setting->GetType() == "string")
    {
      m_settings.try_emplace(setting->name, setting);
      m_strings.try_emplace(number, std::dynamic_pointer_cast<CSkinSettingString>(setting));
      number++;
    }
    else if (setting->GetType() == "bool")
    {
      m_settings.try_emplace(setting->name, setting);
      m_bools.try_emplace(number, std::dynamic_pointer_cast<CSkinSettingBool>(setting));
      number++;
    }
    else
      CLog::Log(LOGWARNING, "CSkinInfo: ignoring setting of unknown type \"{}\"",
                setting->GetType());
  }

  return true;
}

bool CSkinInfo::SettingsToXML(CXBMCTinyXML& doc, AddonInstanceId id /* = ADDON_SETTINGS_ID */) const
{
  // add the <skinsettings> tag
  TiXmlElement rootElement(XML_SETTINGS);
  TiXmlNode *settingsNode = doc.InsertEndChild(rootElement);
  if (settingsNode == nullptr)
  {
    CLog::Log(LOGWARNING, "CSkinInfo: could not create <settings> tag");
    return false;
  }

  TiXmlElement* settingsElement = settingsNode->ToElement();
  std::unique_lock lock(m_settingsCritical);
  for (const auto& [_, settingbool] : m_bools)
  {
    if (!settingbool->Serialize(settingsElement))
      CLog::Log(LOGWARNING, "CSkinInfo: failed to save string setting \"{}\"", settingbool->name);
  }

  for (const auto& [_, settingstring] : m_strings)
  {
    if (!settingstring->Serialize(settingsElement))
      CLog::Log(LOGWARNING, "CSkinInfo: failed to save bool setting \"{}\"", settingstring->name);
  }

  return true;
}

void CSkinSettingUpdateHandler::OnTimeout()
{
  m_addon.SaveSettings();
}

void CSkinSettingUpdateHandler::TriggerSave()
{
  std::unique_lock lock(m_critical);
  if (m_timer.IsRunning())
    m_timer.Restart();
  else
    m_timer.Start(DELAY);
}

} // namespace ADDON
