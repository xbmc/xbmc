/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoFilterList.h"

#include "URL.h"
#include "Util.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/log.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

using namespace KODI;
using namespace GAME;

namespace
{
constexpr const char* PRESETS_ADDON_NAME = "game.shader.presets";
constexpr const char* PRESETS_ADDON_DATA = "special://profile/addon_data/game.shader.presets";
constexpr const char* PRESETS_FOLDER = "filters";

//! @todo Have the add-on give us the xml as a string (or parse it)
#if defined(HAS_GLES)
constexpr const char* LIST_FILENAME = "ShaderPresetsGLSLP_GLES.xml";
#elif defined(HAS_GL)
constexpr const char* LIST_FILENAME = "ShaderPresetsGLSLP.xml";
#else
constexpr const char* LIST_FILENAME = "ShaderPresetsHLSLP.xml";
#endif

// RetroArch's line for the preset another one builds on
constexpr std::string_view REFERENCE_DIRECTIVE = "#reference";

// A preset that only gives another one's parameters new values
struct SavedPreset
{
  std::string basePresetPath;
  std::string parameters; // As lines of the preset
};

std::string GetUserListPath()
{
  return URIUtils::AddFileToFolder(PRESETS_ADDON_DATA, LIST_FILENAME);
}

std::string GetSavedPresetsFolder()
{
  return URIUtils::AddFileToFolder(PRESETS_ADDON_DATA, PRESETS_FOLDER) + "/";
}

std::string GetChildText(const tinyxml2::XMLElement& element, const char* name)
{
  const tinyxml2::XMLElement* child = element.FirstChildElement(name);
  if (child == nullptr || child->GetText() == nullptr)
    return {};

  return child->GetText();
}

void AddChild(CXBMCTinyXML2& xml,
              tinyxml2::XMLElement& parent,
              const char* name,
              const std::string& text)
{
  if (text.empty())
    return;

  tinyxml2::XMLElement* child = xml.NewElement(name);
  child->SetText(text.c_str());
  parent.InsertEndChild(child);
}

bool IsInFolder(const std::string& path, const std::string& folder)
{
  return URIUtils::PathHasParent(path, folder, true);
}

// The path relative to a folder it's in
std::string GetPathInFolder(const std::string& path, const std::string& folder)
{
  std::string translatedFolder = CSpecialProtocol::TranslatePath(folder);
  URIUtils::AddSlashAtEnd(translatedFolder);

  std::string relativePath = CSpecialProtocol::TranslatePath(path).substr(translatedFolder.size());
  if (URIUtils::IsDOSPath(translatedFolder))
    StringUtils::Replace(relativePath, '\\', '/');
  return relativePath;
}

// Moves a file over another, which not every platform does in one step
bool MoveOver(const std::string& from, const std::string& to)
{
  if (XFILE::CFile::Rename(from, to))
    return true;

  const std::string previous = to + ".old";
  if (XFILE::CFile::Exists(previous))
    XFILE::CFile::Delete(previous);
  if (!XFILE::CFile::Rename(to, previous))
    return false;

  if (!XFILE::CFile::Rename(from, to))
  {
    XFILE::CFile::Rename(previous, to);
    return false;
  }

  XFILE::CFile::Delete(previous);
  return true;
}

// Replaces a file only once all of the new one is written
bool ReplaceFile(const std::string& path, std::string_view content)
{
  const std::string temporaryPath = path + ".tmp";

  XFILE::CFile file;
  const bool written =
      file.OpenForWrite(temporaryPath, true) &&
      file.Write(content.data(), content.size()) == static_cast<ssize_t>(content.size());
  file.Close();

  if (written && MoveOver(temporaryPath, path))
    return true;

  CLog::LogF(LOGERROR, "Couldn't write {}", CURL::GetRedacted(path));
  XFILE::CFile::Delete(temporaryPath);
  return false;
}

// Kodi's folder can move, so a preset inside it is referenced from the saved
// preset's folder
std::string MakeReference(const std::string& basePresetPath, const std::string& folder)
{
  const std::string basePath = CSpecialProtocol::TranslatePath(basePresetPath);
  constexpr const char* HOME = "special://home/";
  if (!IsInFolder(basePath, HOME) || !IsInFolder(folder, HOME))
    return basePath;

  std::string reference;
  for (const std::string& part : StringUtils::Split(GetPathInFolder(folder, HOME), '/'))
  {
    if (!part.empty())
      reference += "../";
  }
  reference += GetPathInFolder(basePath, HOME);

  // A folder that is a link leads elsewhere
  if (!XFILE::CFile::Exists(URIUtils::AddFileToFolder(folder, reference)))
    return basePath;

  return reference;
}

bool WriteSavedPreset(const std::string& presetPath, const SavedPreset& preset)
{
  if (!CUtil::CreateDirectoryEx(GetSavedPresetsFolder()))
    return false;

  return ReplaceFile(
      presetPath,
      StringUtils::Format("{} \"{}\"\n{}", REFERENCE_DIRECTIVE,
                          MakeReference(preset.basePresetPath, URIUtils::GetDirectory(presetPath)),
                          preset.parameters));
}

// Reads a preset Kodi saved. A player's own preset can be in the same folder.
std::optional<SavedPreset> ReadSavedPreset(const std::string& presetPath)
{
  if (!IsInFolder(presetPath, GetSavedPresetsFolder()))
    return {};

  std::vector<uint8_t> buffer;
  if (XFILE::CFile().LoadFile(presetPath, buffer) <= 0)
    return {};

  SavedPreset preset;
  for (std::string line : StringUtils::Split(std::string(buffer.begin(), buffer.end()), "\n"))
  {
    StringUtils::Trim(line);
    if (line.empty())
      continue;

    if (line.starts_with(REFERENCE_DIRECTIVE) && preset.basePresetPath.empty())
    {
      std::string reference = line.substr(REFERENCE_DIRECTIVE.size());
      StringUtils::Trim(reference);
      StringUtils::Trim(reference, "\"");
      if (reference.empty())
        return {};

      preset.basePresetPath = std::move(reference);
      continue;
    }

    const size_t assignment = line.find('=');
    if (line.starts_with('#') || assignment == std::string::npos)
      return {};

    std::string value = line.substr(assignment + 1);
    StringUtils::Trim(value);
    StringUtils::Trim(value, "\"");
    if (value.empty() || value.find_first_not_of("0123456789+-.eE") != std::string::npos)
      return {};

    preset.parameters += line + "\n";
  }

  if (preset.basePresetPath.empty())
    return {};

  std::string& basePath = preset.basePresetPath;
  if (!URIUtils::IsURL(basePath) && !URIUtils::IsAbsolutePOSIXPath(basePath) &&
      !URIUtils::IsDOSPath(basePath))
  {
    const std::string folder = CSpecialProtocol::TranslatePath(URIUtils::GetDirectory(presetPath));
    if (URIUtils::IsDOSPath(folder))
      StringUtils::Replace(basePath, '/', '\\');
    basePath = URIUtils::GetRealPath(URIUtils::AddFileToFolder(folder, basePath));
  }

  return preset;
}
} // namespace

bool CVideoFilterList::Load()
{
  m_entries.clear();
  m_presetsFolder.clear();
  m_userListDamaged = false;

  std::string listPath;
  std::unique_ptr<CXBMCTinyXML2> xml;

  const std::string homeAddonPath = CSpecialProtocol::TranslatePath(
      URIUtils::AddFileToFolder("special://home", "addons", PRESETS_ADDON_NAME));
  const std::string systemAddonPath = CSpecialProtocol::TranslatePath(
      URIUtils::AddFileToFolder("special://xbmc", "addons", PRESETS_ADDON_NAME));
  const std::string binAddonPath = CSpecialProtocol::TranslatePath(
      URIUtils::AddFileToFolder("special://xbmcbinaddons", PRESETS_ADDON_NAME));

  const auto loadList = [](const std::string& path)
  {
    auto list = std::make_unique<CXBMCTinyXML2>();
    if (!list->LoadFile(path) || list->RootElement() == nullptr)
    {
      CLog::LogF(LOGERROR, "Couldn't load shader presets from XML, {}", CURL::GetRedacted(path));
      list.reset();
    }
    return list;
  };

  // The player's copy replaces the add-on's list
  const std::string userListPath = CSpecialProtocol::TranslatePath(GetUserListPath());
  std::unique_ptr<CXBMCTinyXML2> userXml;
  if (XFILE::CFile::Exists(userListPath))
  {
    userXml = loadList(userListPath);
    m_userListDamaged = userXml == nullptr;
  }

  for (const auto& basePath : {homeAddonPath, systemAddonPath, binAddonPath})
  {
    listPath = URIUtils::AddFileToFolder(basePath, "resources", LIST_FILENAME);

    CLog::LogF(LOGDEBUG, "Looking for shader preset XML at {}", CURL::GetRedacted(listPath));

    if (!XFILE::CFile::Exists(listPath))
      continue;

    // The relative paths of the player's list start from the add-on's presets too
    const bool useUserList = userXml != nullptr;
    xml = useUserList ? std::move(userXml) : loadList(listPath);
    if (xml)
    {
      m_presetsFolder = URIUtils::GetBasePath(listPath);
      if (useUserList)
        listPath = userListPath;
      break;
    }
  }

  if (!xml)
    return false;

  for (const tinyxml2::XMLElement* child = xml->RootElement()->FirstChildElement();
       child != nullptr; child = child->NextSiblingElement())
  {
    VideoFilterEntry entry{GetChildText(*child, "path"), GetChildText(*child, "name"),
                           GetChildText(*child, "category")};

    // Presets named their category "folder" before
    if (entry.category.empty())
      entry.category = GetChildText(*child, "folder");

    if (!entry.path.empty())
      m_entries.emplace_back(std::move(entry));
  }

  CLog::Log(LOGDEBUG, "Loaded {} shader presets from XML, {}", m_entries.size(),
            CURL::GetRedacted(listPath));

  return true;
}

bool CVideoFilterList::Save()
{
  CXBMCTinyXML2 xml;
  xml.InsertEndChild(xml.NewDeclaration());
  tinyxml2::XMLElement* root = xml.NewElement("presets");
  xml.InsertEndChild(root);

  // In the add-on's own format
  for (const VideoFilterEntry& entry : m_entries)
  {
    tinyxml2::XMLElement* preset = xml.NewElement("preset");
    AddChild(xml, *preset, "path", entry.path);
    AddChild(xml, *preset, "folder", entry.category);
    AddChild(xml, *preset, "name", entry.name);
    root->InsertEndChild(preset);
  }

  if (!CUtil::CreateDirectoryEx(PRESETS_ADDON_DATA))
    return false;

  const std::string listPath = GetUserListPath();

  // A copy that couldn't be read is put aside, as it may only need a small repair
  if (m_userListDamaged && !MoveOver(listPath, listPath + ".bak"))
    return false;
  m_userListDamaged = false;

  tinyxml2::XMLPrinter printer;
  xml.Accept(&printer);
  return ReplaceFile(listPath, {printer.CStr(), static_cast<size_t>(printer.CStrSize() - 1)});
}

std::string CVideoFilterList::GetPresetPath(const VideoFilterEntry& entry) const
{
  return ResolvePath(entry.path, m_presetsFolder);
}

std::string CVideoFilterList::GetListPath(const std::string& presetPath) const
{
  return MakeListPath(presetPath, m_presetsFolder);
}

bool CVideoFilterList::IsSavedPreset(const std::string& presetPath)
{
  return ReadSavedPreset(presetPath).has_value();
}

bool CVideoFilterList::WritePreset(const std::string& presetPath,
                                   const std::string& basePresetPath,
                                   const SHADER::ShaderParameterMap& values)
{
  std::string parameters;
  for (const auto& [paramName, paramValue] : values)
    parameters += StringUtils::Format("{} = \"{:.7g}\"\n", paramName, paramValue);

  // Read before the preset is written, as it can be the one written
  const std::optional<SavedPreset> savedPreset = ReadSavedPreset(basePresetPath);
  return WriteSavedPreset(presetPath, {savedPreset ? savedPreset->basePresetPath : basePresetPath,
                                       std::move(parameters)});
}

bool CVideoFilterList::CopyPreset(const std::string& presetPath,
                                  const std::string& sourcePresetPath)
{
  if (const std::optional<SavedPreset> savedPreset = ReadSavedPreset(sourcePresetPath))
    return WriteSavedPreset(presetPath, *savedPreset);

  return WriteSavedPreset(presetPath, {sourcePresetPath, {}});
}

std::string CVideoFilterList::MakePresetPath(const std::string& name,
                                             const std::string& basePresetPath)
{
  const std::string folder = GetSavedPresetsFolder();
  const std::string filename = CUtil::MakeLegalFileName(name);
  const std::string extension = URIUtils::GetExtension(basePresetPath);

  std::string presetPath = URIUtils::AddFileToFolder(folder, filename + extension);
  for (unsigned int i = 2; XFILE::CFile::Exists(presetPath); ++i)
    presetPath =
        URIUtils::AddFileToFolder(folder, StringUtils::Format("{} {}{}", filename, i, extension));

  return presetPath;
}

std::string CVideoFilterList::ResolvePath(const std::string& listPath,
                                          const std::string& presetsFolder)
{
  if (URIUtils::IsURL(listPath) || URIUtils::IsAbsolutePOSIXPath(listPath) ||
      URIUtils::IsDOSPath(listPath))
    return listPath;

  return URIUtils::AddFileToFolder(presetsFolder, listPath);
}

std::string CVideoFilterList::MakeListPath(const std::string& presetPath,
                                           const std::string& presetsFolder)
{
  // A saved preset has one path, however it was reached
  if (IsInFolder(presetPath, GetSavedPresetsFolder()))
    return URIUtils::AddFileToFolder(GetSavedPresetsFolder(),
                                     GetPathInFolder(presetPath, GetSavedPresetsFolder()));

  if (!IsInFolder(presetPath, presetsFolder))
    return presetPath;

  return GetPathInFolder(presetPath, presetsFolder);
}
