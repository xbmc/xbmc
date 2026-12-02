/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItemHandler.h"

#include "AudioLibrary.h"
#include "DbUrl.h"
#include "FileItemList.h"
#include "FileOperations.h"
#include "JSONRPCFields.h"
#include "JSONServiceDescription.h"
#include "PVREpgFields.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "VideoLibrary.h"
#include "addons/AddonManager.h"
#include "addons/Scraper.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_epg.h" // EPG_TAG_INVALID_UID
#include "filesystem/Directory.h"
#include "imagefiles/ImageFileURL.h"
#include "interfaces/AnnouncementManager.h"
#include "media/LibraryQuery.h"
#include "music/MusicThumbLoader.h"
#include "music/tags/MusicInfoTag.h"
#include "pictures/PictureInfoTag.h"
#include "pvr/PVRManager.h"
#include "pvr/channels/PVRChannel.h"
#include "pvr/channels/PVRChannelGroupMember.h"
#include "pvr/epg/EpgInfoTag.h"
#include "pvr/recordings/PVRRecording.h"
#include "pvr/recordings/PVRRecordings.h"
#include "pvr/timers/PVRTimerInfoTag.h"
#include "pvr/timers/PVRTimers.h"
#include "utils/ArtTypes.h"
#include "utils/Artwork.h"
#include "utils/FileUtils.h"
#include "utils/ISerializable.h"
#include "utils/ItemProperties.h"
#include "utils/SortUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "video/VideoDbContentType.h"
#include "video/VideoInfoTag.h"
#include "video/VideoThumbLoader.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string.h>
#include <string>
#include <vector>

using namespace MUSIC_INFO;
using namespace JSONRPC;
using namespace XFILE;
using KODI::MEDIA::NameOf;
namespace FIELD = KODI::JSONRPC::FIELD;

namespace
{
/*!
 \brief The members of Playlist.Item that name a library entry by its identifier
 \return the identifier names, empty when the service description has not been parsed
 */
std::set<std::string> LibraryIdentifiers()
{
  std::set<std::string> identifiers;

  const JSONSchemaTypeDefinitionPtr item{CJSONServiceDescription::GetType("Playlist.Item")};
  const JSONSchemaTypeDefinitionPtr libraryId{CJSONServiceDescription::GetType("Library.Id")};
  if (!item || !libraryId)
    return identifiers;

  for (const auto& alternative : item->unionTypes)
  {
    for (auto property = alternative->properties.begin(); property != alternative->properties.end();
         ++property)
    {
      if (property->second->referencedType == libraryId)
        identifiers.insert(property->first);
    }
  }

  return identifiers;
}

//! A started thumbnail loader for items like \p item, or none for an item no loader serves
std::unique_ptr<CThumbLoader> ThumbLoaderFor(const CFileItem& item)
{
  std::unique_ptr<CThumbLoader> loader;
  if (item.HasVideoInfoTag())
    loader = std::make_unique<CVideoThumbLoader>();
  else if (item.HasMusicInfoTag())
    loader = std::make_unique<CMusicThumbLoader>();

  if (loader)
    loader->OnLoaderStart();
  return loader;
}

bool IsLibraryItem(const CFileItem& item)
{
  return (item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId > -1) ||
         (item.HasMusicInfoTag() && item.GetMusicInfoTag()->GetDatabaseId() > -1);
}

bool GetXspFiltering(const std::string& type, const CVariant& filter, std::string& xsp)
{
  if (type.empty() || !filter.isObject())
  {
    return false;
  }

  CVariant xspObj(CVariant::VariantTypeObject);
  xspObj["type"] = type;

  if (filter.isMember("field"))
  {
    xspObj["rules"]["and"] = CVariant(CVariant::VariantTypeArray);
    xspObj["rules"]["and"].push_back(filter);
  }
  else
  {
    xspObj["rules"] = filter;
  }

  KODI::MEDIA::CLibraryQuery playlist;
  return playlist.Load(xspObj) && playlist.SaveAsJson(xsp, false);
}
} // unnamed namespace

bool CFileItemHandler::GetField(const std::string& field,
                                const CVariant& info,
                                const std::shared_ptr<CFileItem>& item,
                                CVariant& result,
                                bool& fetchedArt,
                                std::optional<std::shared_ptr<PVR::CPVRRecording>>& epgRecording,
                                std::optional<std::shared_ptr<PVR::CPVRTimerInfoTag>>& epgTimer,
                                CThumbLoader* thumbLoader /* = nullptr */)
{
  auto& pvrManager{CServiceBroker::GetPVRManager()};
  if (result.isMember(field) && !result[field].empty())
    return true;

  // overwrite serialized values
  if (item)
  {
    if (field == FIELD::MIME_TYPE && item->GetMimeType().empty())
    {
      item->FillInMimeType(false);
      result[field] = item->GetMimeType();
      return true;
    }

    if (item->HasPVRChannelInfoTag())
    {
      // Translate PVR.Details.Broadcast -> List.Item.Base format
      if (field == FIELD::CAST)
      {
        // string -> Video.Cast
        result[field] = TranslateEpgCast(info[field].asString());
        return true;
      }
      else if (field == "director" || field == "writer")
      {
        // string -> Array.String
        result[field] = StringUtils::Split(info[field].asString(), EPG_STRING_TOKEN_SEPARATOR);
        return true;
      }
      else if (field == "isRecording")
      {
        result[field] = pvrManager.Timers()->IsRecordingOnChannel(*item->GetPVRChannelInfoTag());
        return true;
      }
      else if (field == "broadcastNow" || field == "broadcastNext")
      {
        // Both slots are PVR.Details.Broadcast, whose label and field set only the handler supplies
        const std::shared_ptr<const PVR::CPVRChannel> channel{item->GetPVRChannelInfoTag()};
        const std::shared_ptr<PVR::CPVREpgInfoTag> tag{
            field == "broadcastNow" ? channel->GetEPGNow() : channel->GetEPGNext()};
        if (tag)
        {
          HandleFileItem("broadcastId", false, field.c_str(), std::make_shared<CFileItem>(tag),
                         CVariant{CVariant::VariantTypeObject}, BroadcastFields(), result, false);
        }
        return true;
      }
    }

    if (item->HasEPGInfoTag())
    {
      if (field == "hasTimer" || field == "hasReminder" || field == "hasTimerRule")
      {
        if (!epgTimer.has_value())
        {
          epgTimer = pvrManager.Timers()->GetTimerForEpgTag(item->GetEPGInfoTag());
        }

        const std::shared_ptr<PVR::CPVRTimerInfoTag>& timer{*epgTimer};
        if (field == "hasTimer")
          result[field] = (timer != nullptr);
        else if (field == "hasReminder")
          result[field] = (timer && timer->IsReminder());
        else
          result[field] = (timer && timer->HasParent());
        return true;
      }
      else if (field == "hasRecording" || field == "recording" || field == "recordingId")
      {
        if (!epgRecording.has_value())
        {
          epgRecording = pvrManager.Recordings()->GetRecordingForEpgTag(item->GetEPGInfoTag());
        }

        const std::shared_ptr<PVR::CPVRRecording>& recording{*epgRecording};
        if (field == "hasRecording")
        {
          result[field] = (recording != nullptr);
        }
        else if (field == "recording")
        {
          result[field] = recording ? recording->m_strFileNameAndPath : "";
        }
        else
        {
          result[field] = recording ? static_cast<int>(recording->RecordingID()) : -1;
        }
        return true;
      }
    }
  }

  // check for serialized values
  if (info.isMember(field) && !info[field].isNull())
  {
    result[field] = info[field];
    return true;
  }

  // check if the field requires special handling
  if (item)
  {
    // item properties keep Kodi's own lowercase names
    const std::string property = StringUtils::ToLower(std::string_view{field});

    if (item->IsAlbum())
    {
      if (field == "albumLabel")
      {
        result[field] = item->GetProperty("album_label");
        return true;
      }
      if (item->HasProperty("album_" + property + "_array"))
      {
        result[field] = item->GetProperty("album_" + property + "_array");
        return true;
      }
      if (item->HasProperty("album_" + property))
      {
        result[field] = item->GetProperty("album_" + property);
        return true;
      }
    }

    if (item->HasProperty("artist_" + property + "_array"))
    {
      result[field] = item->GetProperty("artist_" + property + "_array");
      return true;
    }
    if (item->HasProperty("artist_" + property))
    {
      result[field] = item->GetProperty("artist_" + property);
      return true;
    }

    const auto fillLibraryArt = [&](bool missing)
    {
      if (thumbLoader && missing && !fetchedArt && IsLibraryItem(*item))
      {
        thumbLoader->FillLibraryArt(*item);
        fetchedArt = true;
      }
    };

    if (field == "art")
    {
      fillLibraryArt(!item->GetProperty(KODI::ITEM::PROPERTY::LIBRARY_ART_FILLED).asBoolean());

      const KODI::ART::Artwork& artMap = item->GetArt();
      CVariant artObj(CVariant::VariantTypeObject);
      for (const auto& artIt : artMap)
      {
        if (!artIt.second.empty())
          artObj[artIt.first] = IMAGE_FILES::URLFromFile(artIt.second);
      }

      result["art"] = artObj;
      return true;
    }

    if (field == "thumbnail")
    {
      if (thumbLoader && !item->HasArt(KODI::ART::TYPE::THUMB) && !fetchedArt &&
          IsLibraryItem(*item))
        fillLibraryArt(true);
      else if (item->HasPictureInfoTag() && !item->HasArt(KODI::ART::TYPE::THUMB))
        item->SetArt(KODI::ART::TYPE::THUMB, IMAGE_FILES::URLFromFile(item->GetPath()));

      result["thumbnail"] = item->HasArt(KODI::ART::TYPE::THUMB)
                                ? IMAGE_FILES::URLFromFile(item->GetArt(KODI::ART::TYPE::THUMB))
                                : "";

      return true;
    }

    if (field == "fanart")
    {
      fillLibraryArt(!item->HasArt(KODI::ART::TYPE::FANART));
      result["fanart"] = item->HasArt(KODI::ART::TYPE::FANART)
                             ? IMAGE_FILES::URLFromFile(item->GetArt(KODI::ART::TYPE::FANART))
                             : "";

      return true;
    }

    if (item->HasVideoInfoTag() && item->GetVideoContentType() == VideoDbContentType::TVSHOWS)
    {
      if (item->GetVideoInfoTag()->m_iSeason < 0 && field == "season")
      {
        result[field] =
            static_cast<int>(item->GetProperty(KODI::ITEM::PROPERTY::TOTAL_SEASONS).asInteger());
        return true;
      }
      if (field == "watchedEpisodes")
      {
        result[field] =
            static_cast<int>(item->GetProperty(KODI::ITEM::PROPERTY::WATCHED_EPISODES).asInteger());
        return true;
      }
    }

    if (item->HasProperty(property))
    {
      result[field] = item->GetProperty(property);
      return true;
    }
  }

  return false;
}

void CFileItemHandler::FillDetails(const ISerializable* info,
                                   const std::shared_ptr<CFileItem>& item,
                                   std::set<std::string>& fields,
                                   CVariant& result,
                                   CThumbLoader* thumbLoader /* = nullptr */)
{
  if (info == nullptr || fields.empty())
    return;

  CVariant serialization;
  info->Serialize(serialization);

  bool fetchedArt = false;
  std::optional<std::shared_ptr<PVR::CPVRRecording>> epgRecording;
  std::optional<std::shared_ptr<PVR::CPVRTimerInfoTag>> epgTimer;

  std::set<std::string> originalFields = fields;

  for (const auto& fieldIt : originalFields)
  {
    if (GetField(fieldIt, serialization, item, result, fetchedArt, epgRecording, epgTimer,
                 thumbLoader) &&
        result.isMember(fieldIt) && !result[fieldIt].empty())
      fields.erase(fieldIt);
  }
}

void CFileItemHandler::HandleFileItemList(const char *ID, bool allowFile, const char *resultname, CFileItemList &items, const CVariant &parameterObject, CVariant &result, bool sortLimit /* = true */)
{
  HandleFileItemList(ID, allowFile, resultname, items, parameterObject, result, items.Size(), sortLimit);
}

void CFileItemHandler::HandleFileItemList(const char *ID, bool allowFile, const char *resultname, CFileItemList &items, const CVariant &parameterObject, CVariant &result, int size, bool sortLimit /* = true */)
{
  int start, end;
  HandleLimits(parameterObject, result, size, start, end);

  if (sortLimit)
    Sort(items, parameterObject);
  else
  {
    start = 0;
    end = items.Size();
  }

  const std::unique_ptr<CThumbLoader> thumbLoader =
      end - start > 0 ? ThumbLoaderFor(*items.Get(start)) : nullptr;

  const std::set<std::string> fields{RequestedFields(parameterObject)};

  result[resultname].reserve(static_cast<size_t>(end - start));
  for (int i = start; i < end; i++)
  {
    CFileItemPtr item = items.Get(i);
    HandleFileItem(ID, allowFile, resultname, item, parameterObject, fields, result, true,
                   thumbLoader.get());
  }
}

void CFileItemHandler::HandleFileItem(const char* ID,
                                      bool allowFile,
                                      const char* resultname,
                                      const std::shared_ptr<CFileItem>& item,
                                      const CVariant& parameterObject,
                                      const CVariant& validFields,
                                      CVariant& result,
                                      bool append /* = true */,
                                      CThumbLoader* thumbLoader /* = nullptr */)
{
  HandleFileItem(ID, allowFile, resultname, item, parameterObject, FieldNames(validFields), result,
                 append, thumbLoader);
}

void CFileItemHandler::HandleFileItem(const char* ID,
                                      bool allowFile,
                                      const char* resultname,
                                      const std::shared_ptr<CFileItem>& item,
                                      const CVariant& parameterObject,
                                      const std::set<std::string>& validFields,
                                      CVariant& result,
                                      bool append /* = true */,
                                      CThumbLoader* thumbLoader /* = nullptr */)
{
  CVariant object;
  std::set<std::string> fields(validFields.begin(), validFields.end());

  if (item.get())
  {
    if (fields.erase("file") > 0 && allowFile)
    {
      // A folder reports its own path so that file agrees with filetype
      if (fields.contains(FIELD::FILE_TYPE) && item->IsFolder())
        object["file"] = item->GetPath();
      else if (item->HasVideoInfoTag() && !item->GetVideoInfoTag()->GetPath().empty())
        object["file"] = item->GetVideoInfoTag()->GetPath();
      if (item->HasMusicInfoTag() && !item->GetMusicInfoTag()->GetURL().empty())
        object["file"] = item->GetMusicInfoTag()->GetURL();
      if (item->HasPVRTimerInfoTag() && !item->GetPVRTimerInfoTag()->Path().empty())
        object["file"] = item->GetPVRTimerInfoTag()->Path();

      if (!object.isMember("file"))
        object["file"] = item->GetDynPath();
    }

    if (item->HasProperty(KODI::ITEM::PROPERTY::PLAYLIST_DISPLAY_ORDER))
    {
      object["position"] = item->GetProperty(KODI::ITEM::PROPERTY::PLAYLIST_POSITION);
      object["displayOrder"] = item->GetProperty(KODI::ITEM::PROPERTY::PLAYLIST_DISPLAY_ORDER);
    }

    if (fields.erase("mediaPath") > 0)
      object["mediaPath"] = item->GetPath();
    if (fields.erase("dynPath") > 0)
      object["dynPath"] = item->GetDynPath();

    if (ID)
    {
      if (item->HasPVRChannelInfoTag() && item->GetPVRChannelInfoTag()->ChannelID() > 0)
         object[ID] = item->GetPVRChannelInfoTag()->ChannelID();
      else if (item->HasEPGInfoTag() && item->GetEPGInfoTag()->DatabaseID() > 0)
        object[ID] = item->GetEPGInfoTag()->DatabaseID();
      else if (item->HasPVRRecordingInfoTag() && item->GetPVRRecordingInfoTag()->RecordingID() > 0)
        object[ID] = item->GetPVRRecordingInfoTag()->RecordingID();
      else if (item->HasPVRTimerInfoTag() && item->GetPVRTimerInfoTag()->TimerID() > 0)
        object[ID] = item->GetPVRTimerInfoTag()->TimerID();
      else if (item->HasMusicInfoTag() && item->GetMusicInfoTag()->GetDatabaseId() > 0)
        object[ID] = item->GetMusicInfoTag()->GetDatabaseId();
      else if (item->HasVideoInfoTag() && item->GetVideoInfoTag()->m_iDbId > 0)
        object[ID] = item->GetVideoInfoTag()->m_iDbId;

      if (StringUtils::CompareNoCase(ID, "id") == 0)
      {
        if (item->HasPVRChannelInfoTag())
          object["type"] = "channel";
        else if (item->HasPVRRecordingInfoTag())
          object["type"] = "recording";
        else if (item->HasMusicInfoTag())
        {
          const KODI::MEDIA::TYPE type = item->GetMusicInfoTag()->GetMediaType();
          if (type == KODI::MEDIA::TYPE::ALBUM || type == KODI::MEDIA::TYPE::SONG ||
              type == KODI::MEDIA::TYPE::ARTIST)
            object["type"] = NameOf(type);
          else if (!item->IsFolder())
            object["type"] = NameOf(KODI::MEDIA::TYPE::SONG);
        }
        else if (item->HasVideoInfoTag() && !item->GetVideoInfoTag()->m_type.empty())
        {
          const KODI::MEDIA::TYPE type = item->GetVideoInfoTag()->GetMediaType();
          if (type == KODI::MEDIA::TYPE::MOVIE || type == KODI::MEDIA::TYPE::TV_SHOW ||
              type == KODI::MEDIA::TYPE::EPISODE || type == KODI::MEDIA::TYPE::MUSIC_VIDEO)
            object["type"] = NameOf(type);
        }
        else if (item->HasPictureInfoTag())
          object["type"] = "picture";

        if (!object.isMember("type"))
          object["type"] = "unknown";

        if (fields.contains(FIELD::FILE_TYPE))
          object[FIELD::FILE_TYPE] = item->IsFolder() ? "directory" : "file";
      }
    }

    std::unique_ptr<CThumbLoader> ownLoader;
    if (!thumbLoader)
    {
      ownLoader = ThumbLoaderFor(*item);
      thumbLoader = ownLoader.get();
    }

    if (item->HasPVRChannelInfoTag())
      FillDetails(item->GetPVRChannelInfoTag().get(), item, fields, object, thumbLoader);
    if (item->HasPVRChannelGroupMemberInfoTag())
      FillDetails(item->GetPVRChannelGroupMemberInfoTag().get(), item, fields, object, thumbLoader);
    if (item->HasEPGInfoTag())
      FillDetails(item->GetEPGInfoTag().get(), item, fields, object, thumbLoader);
    if (item->HasPVRRecordingInfoTag())
      FillDetails(item->GetPVRRecordingInfoTag().get(), item, fields, object, thumbLoader);
    if (item->HasPVRTimerInfoTag())
      FillDetails(item->GetPVRTimerInfoTag().get(), item, fields, object, thumbLoader);
    if (item->HasVideoInfoTag())
      FillDetails(item->GetVideoInfoTag(), item, fields, object, thumbLoader);
    if (item->HasMusicInfoTag())
      FillDetails(item->GetMusicInfoTag(), item, fields, object, thumbLoader);
    if (item->HasPictureInfoTag())
      FillDetails(item->GetPictureInfoTag(), item, fields, object, thumbLoader);

    FillDetails(item.get(), item, fields, object, thumbLoader);

    object["label"] = item->GetLabel();
  }
  else
    object = CVariant(CVariant::VariantTypeNull);

  if (resultname)
  {
    if (append)
      result[resultname].append(object);
    else
      result[resultname] = object;
  }
}

bool CFileItemHandler::ApplyFilter(const CVariant& filter,
                                   std::span<const FilterField> fields,
                                   const std::string& rulesType,
                                   CDbUrl& url)
{
  for (const FilterField& field : fields)
  {
    if (!filter.isMember(field.name))
      continue;

    if (field.number)
      url.AddOption(field.option, static_cast<int>(filter[field.name].asInteger()));
    else
      url.AddOption(field.option, filter[field.name].asString());
    return true;
  }

  if (!filter.isObject())
    return true;

  std::string xsp;
  if (!GetXspFiltering(rulesType, filter, xsp))
    return false;

  url.AddOption("xsp", xsp);
  return true;
}

bool CFileItemHandler::FillFileItemList(const CVariant &parameterObject, CFileItemList &list)
{
  CAudioLibrary::FillFileItemList(parameterObject, list);
  CVideoLibrary::FillFileItemList(parameterObject, list);
  CFileOperations::FillFileItemList(parameterObject, list);

  std::string file = parameterObject["file"].asString();
  if (!file.empty() &&
      (URIUtils::IsURL(file) || (CFileUtils::Exists(file) && !CDirectory::Exists(file))))
  {
    bool added = false;
    for (int index = 0; index < list.Size(); index++)
    {
      if (list[index]->GetDynPath() == file ||
          list[index]->GetMusicInfoTag()->GetURL() == file || list[index]->GetVideoInfoTag()->GetPath() == file)
      {
        added = true;
        break;
      }
    }

    if (!added)
    {
      CFileItemPtr item = std::make_shared<CFileItem>(file, false);
      if (item->IsPicture())
      {
        CPictureInfoTag picture;
        picture.Load(item->GetPath());
        *item->GetPictureInfoTag() = picture;
      }
      if (item->GetLabel().empty())
      {
        item->SetLabel(CUtil::GetTitleFromPath(file, false));
        if (item->GetLabel().empty())
          item->SetLabel(URIUtils::GetFileName(file));
      }
      list.Add(item);
    }
  }

  return (list.Size() > 0);
}

JSONRPC_STATUS CFileItemHandler::DiagnoseUnresolvedItem(const CVariant& item, CVariant& result)
{
  const std::string file{item["file"].asString()};
  if (!file.empty() && !URIUtils::IsURL(file) && !CFileUtils::Exists(file, false))
  {
    // A directory named as a file is a malformed request, not a reference that has gone stale
    if (XFILE::CDirectory::Exists(file, false))
      return Fail(result, InvalidParams, Reason::NotAFile, Target(item, "file"));
    return Fail(result, NotFound, Reason::NoSuchPath, Target(item, "file"));
  }

  const std::string directory{item["directory"].asString()};
  if (!directory.empty() && !XFILE::CDirectory::Exists(directory, false))
    return Fail(result, NotFound, Reason::NoSuchPath, Target(item, "directory"));

  for (const std::string& identifier : LibraryIdentifiers())
  {
    if (item[identifier].asInteger(-1) > 0)
      return Fail(result, NotFound, Reason::NoSuchItem, Target(item, identifier));
  }

  return Fail(result, InvalidParams, Reason::NotPlayable);
}

JSONRPC_STATUS CFileItemHandler::CheckAgainstType(const char* type,
                                                  const char* parameter,
                                                  const CVariant& value,
                                                  CVariant& checked,
                                                  CVariant& errorData)
{
  const JSONSchemaTypeDefinitionPtr definition{CJSONServiceDescription::GetType(type)};
  if (!definition)
    return InternalError;

  CVariant data;
  const JSONRPC_STATUS status{definition->Check(value, checked, data)};
  if (status != OK)
  {
    errorData = data;
    errorData["name"] = parameter;
  }
  return status;
}

JSONRPC_STATUS CFileItemHandler::RefuseForKind(const char* parameter,
                                               KODI::MEDIA::TYPE kind,
                                               CVariant& errorData)
{
  errorData = CVariant(CVariant::VariantTypeObject);
  errorData["name"] = parameter;
  errorData["message"] = StringUtils::Format("Not accepted for a {}", kind);
  return InvalidParams;
}

void CFileItemHandler::RenameList(CVariant& result, const char* from, const char* to)
{
  CVariant list{CVariant::VariantTypeArray};
  if (result.isMember(from))
  {
    if (result[from].isArray())
      list = std::move(result[from]);
    result.erase(from);
  }
  result[to] = std::move(list);
}

CVariant CFileItemHandler::GivenMembers(const CVariant& object)
{
  CVariant given{CVariant::VariantTypeObject};
  for (auto member = object.begin_map(); member != object.end_map(); ++member)
  {
    if (!member->second.isNull())
      given[member->first] = member->second;
  }
  return given;
}

CVariant CFileItemHandler::ReadableNames(const CVariant& values, const char* fieldsType)
{
  CVariant names{CVariant::VariantTypeArray};
  const JSONSchemaTypeDefinitionPtr fields{CJSONServiceDescription::GetType(fieldsType)};
  if (!fields || !fields->items)
    return names;

  const std::vector<CVariant>& readable{fields->items->enums};
  for (auto value = values.begin_map(); value != values.end_map(); ++value)
  {
    if (!value->second.isNull() &&
        std::ranges::find(readable, CVariant{value->first}) != readable.end())
      names.push_back(value->first);
  }
  return names;
}

void CFileItemHandler::AnnounceChange(ANNOUNCEMENT::AnnouncementFlag library,
                                      KODI::MEDIA::TYPE kind,
                                      int id,
                                      const CVariant& names,
                                      const CVariant& item)
{
  if (names.empty())
    return;

  CVariant properties{CVariant::VariantTypeObject};
  for (auto name = names.begin_array(); name != names.end_array(); ++name)
  {
    if (item.isMember(name->asString()))
      properties[name->asString()] = item[name->asString()];
  }
  ANNOUNCEMENT::EVENT::LIBRARY::Update update{
      .type = kind, .id = id, .properties = std::move(properties)};
  if (library == ANNOUNCEMENT::VideoLibrary)
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{std::move(update)});
  else
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::AudioLibraryEvent{std::move(update)});
}

bool CFileItemHandler::EditArtwork(const CVariant& art,
                                   KODI::ART::Artwork& artwork,
                                   std::set<std::string, std::less<>>& removed)
{
  bool set = false;
  for (CVariant::const_iterator_map artIt = art.begin_map(); artIt != art.end_map(); ++artIt)
  {
    if (artIt->second.isString() && !artIt->second.asString().empty())
    {
      artwork[artIt->first] = IMAGE_FILES::ToCacheKey(artIt->second.asString());
      set = true;
    }
    else if (artIt->second.isNull())
    {
      artwork.erase(artIt->first);
      removed.insert(artIt->first);
    }
  }
  return set;
}

JSONRPC_STATUS CFileItemHandler::ResolveScraper(const std::string& scraperId,
                                                ADDON::ContentType content,
                                                const std::string& settings,
                                                std::shared_ptr<ADDON::CScraper>& scraper,
                                                CVariant& result)
{
  // Looked up by type: a scraper serving more than one content type has an instance per
  // type, and the binding is stored with the instance's own content.
  ADDON::AddonPtr addon;
  ADDON::CAddonMgr& addonMgr = CServiceBroker::GetAddonMgr();
  if (!addonMgr.GetAddon(scraperId, addon, ADDON::ScraperTypeFromContent(content),
                         ADDON::OnlyEnabled::CHOICE_YES))
  {
    if (!addonMgr.GetAddon(scraperId, addon, ADDON::OnlyEnabled::CHOICE_YES))
      return Fail(result, NotFound, Reason::NoSuchAddon, Target("scraperId", scraperId));
    return InvalidParams;
  }

  scraper = std::dynamic_pointer_cast<ADDON::CScraper>(addon);
  if (!scraper)
    return InvalidParams;

  // Without supplied XML a failure is the scraper's own defaults, not the caller's doing.
  if (!scraper->SetPathSettings(content, settings) && !settings.empty())
    return InvalidParams;

  return OK;
}

void CFileItemHandler::Sort(CFileItemList &items, const CVariant &parameterObject)
{
  SortDescription sorting;
  if (!ParseSorting(parameterObject, sorting.sortBy, sorting.sortOrder, sorting.sortAttributes))
    return;

  items.Sort(sorting);
}
