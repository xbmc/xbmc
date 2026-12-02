/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "IJSONRPCAnnouncer.h"

#include "AudioLibrary.h"
#include "JSONServiceDescription.h"
#include "VideoLibrary.h"
#include "interfaces/AnnouncementEvents.h"
#include "interfaces/AnnouncementMessages.h"
#include "interfaces/PlaybackValues.h"
#include "media/MediaType.h"
#include "utils/JSONVariantWriter.h"
#include "utils/Variant.h"

#include <cstdint>
#include <utility>
#include <variant>

namespace JSONRPC
{

std::string IJSONRPCAnnouncer::AnnouncementToJSONRPC(const ANNOUNCEMENT::Announcement& announcement,
                                                     bool compactOutput)
{
  const ANNOUNCEMENT::AnnouncementFlag flag = ANNOUNCEMENT::FlagOf(announcement);

  CVariant root;
  root["jsonrpc"] = "2.0";

  std::string name = ANNOUNCEMENT::MessageOf(announcement);
  CVariant payload = ANNOUNCEMENT::NotificationDataOf(announcement);
  AsPropertiesChanged(announcement, name, payload);
  if (!AsItemNotification(announcement, name, payload))
  {
    return {};
  }

  std::string namespaceMethod = ANNOUNCEMENT::AnnouncementFlagToString(flag);
  namespaceMethod += ".";
  namespaceMethod += name;
  // Other carries what add-ons and clients send each other, under names of their own
  if (flag != ANNOUNCEMENT::Other && !CJSONServiceDescription::HasNotification(namespaceMethod))
  {
    return {};
  }
  root["method"] = namespaceMethod;

  root["params"]["data"] = payload;
  root["params"]["sender"] = ANNOUNCEMENT::SenderOf(announcement);

  std::string str;
  CJSONVariantWriter::Write(root, str, compactOutput);

  return str;
}

void IJSONRPCAnnouncer::AsPropertiesChanged(const ANNOUNCEMENT::Announcement& announcement,
                                            std::string& method,
                                            CVariant& data)
{
  const auto* event = std::get_if<ANNOUNCEMENT::PlayerEvent>(&announcement);
  if (event == nullptr)
  {
    return;
  }

  using namespace ANNOUNCEMENT::EVENT::PLAYER;
  CVariant properties(CVariant::VariantTypeObject);
  KODI::MEDIA::Streams streams{};
  if (const auto* pause = std::get_if<Pause>(event))
  {
    properties["speed"] = 0;
    streams = pause->streams;
  }
  else if (const auto* resume = std::get_if<Resume>(event))
  {
    properties["speed"] = 1;
    streams = resume->streams;
  }
  else if (const auto* speedChanged = std::get_if<SpeedChanged>(event))
  {
    properties["speed"] = speedChanged->speed;
    streams = speedChanged->streams;
  }
  else if (const auto* seek = std::get_if<Seek>(event))
  {
    KODI::INTERFACES::MillisecondsToTimeObject(static_cast<int>(seek->time.count()),
                                               properties["time"]);
    streams = seek->streams;
  }
  else
  {
    return;
  }

  CVariant changed(CVariant::VariantTypeObject);
  changed["properties"] = std::move(properties);
  changed["player"]["players"] = ANNOUNCEMENT::PlayersOf(streams);
  method = ANNOUNCEMENT::MESSAGE::ON_PROPERTIES_CHANGED;
  data = std::move(changed);
}

bool IJSONRPCAnnouncer::AsItemNotification(const ANNOUNCEMENT::Announcement& announcement,
                                           std::string& method,
                                           CVariant& data)
{
  const auto* video = std::get_if<ANNOUNCEMENT::VideoLibraryEvent>(&announcement);
  const ANNOUNCEMENT::LibraryEvent* event = video;
  if (event == nullptr)
  {
    event = std::get_if<ANNOUNCEMENT::AudioLibraryEvent>(&announcement);
  }
  if (event == nullptr)
  {
    return true;
  }

  const auto* update = std::get_if<ANNOUNCEMENT::EVENT::LIBRARY::Update>(event);
  const auto* remove = std::get_if<ANNOUNCEMENT::EVENT::LIBRARY::Remove>(event);
  if (update == nullptr && remove == nullptr)
  {
    return true;
  }

  KODI::MEDIA::TYPE type = update ? update->type : remove->type;
  int64_t id = update ? update->id : remove->id;
  std::string kind = KODI::MEDIA::NameOf(type);
  if (update && !update->otherType.empty())
  {
    kind = update->otherType;
    type = KODI::MEDIA::MediaTypeOf(kind);
  }
  if (update && update->item)
  {
    // an item the event carries is known by its description
    const CVariant& item = data["item"];
    kind = item["type"].asString();
    type = KODI::MEDIA::MediaTypeOf(kind);
    id = item["id"].asInteger(-1);
  }

  const bool isKind = video ? CVideoLibrary::IsItemKind(type) : CAudioLibrary::IsItemKind(type);
  if (id <= 0 || !isKind)
  {
    return false;
  }

  const bool added = update && update->added;
  CVariant changed(CVariant::VariantTypeObject);
  changed["item"]["kind"] = kind;
  changed["item"]["id"] = id;
  if (update && !added)
  {
    if (update->properties)
    {
      changed["properties"] = *update->properties;
    }
    else if (update->playCount)
    {
      changed["properties"]["playCount"] = *update->playCount;
    }
  }
  if (update ? update->transaction : remove->transaction)
  {
    changed["transaction"] = true;
  }

  method = remove  ? ANNOUNCEMENT::MESSAGE::ON_ITEM_REMOVED
           : added ? ANNOUNCEMENT::MESSAGE::ON_ITEM_ADDED
                   : ANNOUNCEMENT::MESSAGE::ON_ITEM_PROPERTIES_CHANGED;
  data = std::move(changed);
  return true;
}

} // namespace JSONRPC
