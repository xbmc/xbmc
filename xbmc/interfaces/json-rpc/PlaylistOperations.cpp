/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlaylistOperations.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "PublishedPlayLists.h"
#include "ServiceBroker.h"
#include "application/ApplicationPlayLists.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/MessengerPayload.h"
#include "pictures/PictureInfoTag.h"
#include "pictures/SlideShowDelegator.h"
#include "playlists/PlayList.h"
#include "utils/ItemProperties.h"
#include "utils/Variant.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace JSONRPC;
using namespace KODI;
using KODI::MESSAGING::TransferToMessenger;

namespace
{
const PublishedPlayList* NamedIn(const CVariant& parameterObject)
{
  return FindPublished(parameterObject["playlist"].asString());
}

bool IsMediaAccepted(KODI::MEDIA::MediaSection media, const CVariant& item)
{
  if (!item.isMember("media"))
    return true;
  using enum KODI::MEDIA::MediaSection;
  const auto requested = KODI::MEDIA::MediaSectionFromName(item["media"].asString());
  // the slideshow shows video as well as pictures
  return requested &&
         (*requested == FILES || *requested == media || (media == PICTURES && *requested == VIDEO));
}

CVariant UnresolvedEntry(const CVariant& item, const CVariant& diagnosis)
{
  CVariant entry{CVariant::VariantTypeObject};
  entry["item"] = item;
  entry["reason"] = diagnosis["reason"];
  return entry;
}

CVariant PlayListTarget(const PublishedPlayList& playList)
{
  return Target("playlist", std::string{playList.name});
}

//! Finds the playlist an edit names in \p playList; the slideshow's list takes no edits
JSONRPC_STATUS FindEditable(const CVariant& parameterObject,
                            CVariant& result,
                            const PublishedPlayList*& playList)
{
  playList = NamedIn(parameterObject);
  if (!playList)
  {
    return FailedToExecute;
  }
  if (!playList->type)
  {
    return Fail(result, FailedToExecute, Reason::NotApplicable, PlayListTarget(*playList));
  }
  return OK;
}

/*!
 * \brief Set a playlist's shuffle: true, false or "toggle". Asking for the state in force changes
 * nothing.
 * \return ACK, or FailedToExecute if the change did not take.
 */
JSONRPC_STATUS ApplyShuffle(PLAYLIST::Type type, const CVariant& shuffle)
{
  const auto playLists = CServiceBroker::GetPlayLists();
  const bool before = playLists->IsShuffled(type);
  if (!shuffle.isBoolean() || shuffle.asBoolean() != before)
    CServiceBroker::GetAppMessenger()->SendMsg(
        TMSG_PLAYLISTPLAYER_SHUFFLE, static_cast<int>(type),
        shuffle.isBoolean() ? static_cast<int>(shuffle.asBoolean()) : -1);

  const bool after = playLists->IsShuffled(type);
  if (shuffle.isBoolean() ? after != shuffle.asBoolean() : after == before)
    return FailedToExecute;
  return ACK;
}

/*!
 * \brief Set a playlist's repeat: "off", "one", "all" or "cycle".
 * \return ACK, or FailedToExecute if the change did not take.
 */
JSONRPC_STATUS ApplyRepeat(PLAYLIST::Type type, const CVariant& repeat)
{
  const auto playLists = CServiceBroker::GetPlayLists();
  const std::string wanted = repeat.asString();
  const PLAYLIST::Repeat before = playLists->GetRepeat(type);

  CServiceBroker::GetAppMessenger()->SendMsg(TMSG_PLAYLISTPLAYER_REPEAT, static_cast<int>(type), -1,
                                             nullptr, wanted);

  const PLAYLIST::Repeat after = playLists->GetRepeat(type);
  if (wanted == "cycle")
    return after == before ? FailedToExecute : ACK;
  return PLAYLIST::RepeatFromName(wanted) == after ? ACK : FailedToExecute;
}

//! Fails as not-applicable when asked to unshuffle: a running slideshow cannot be.
JSONRPC_STATUS ShuffleSlideshow(const CVariant& shuffle, CVariant& result)
{
  CSlideShowDelegator& slideShow = CServiceBroker::GetSlideShowDelegator();
  if (slideShow.NumSlides() < 0)
    return FailedToExecute;

  const bool toggle = shuffle.isString();
  if (slideShow.IsShuffled())
  {
    if ((shuffle.isBoolean() && !shuffle.asBoolean()) || toggle)
      return Fail(result, FailedToExecute, Reason::NotApplicable);
    return ACK;
  }

  if ((shuffle.isBoolean() && shuffle.asBoolean()) || toggle)
    slideShow.Shuffle();
  return ACK;
}
} // namespace

JSONRPC_STATUS CPlaylistOperations::ReadItems(KODI::MEDIA::MediaSection media,
                                              const CVariant& itemParam,
                                              CFileItemList& items,
                                              CVariant& unresolved,
                                              CVariant& failure)
{
  JSONRPC_STATUS nothingAdded = InvalidParams;
  std::vector<CVariant> requested;
  if (itemParam.isArray())
    requested.assign(itemParam.begin_array(), itemParam.end_array());
  else
    requested.push_back(itemParam);

  for (CVariant& item : requested)
  {
    // kept as the client wrote it; "media" below is added here, not requested
    const CVariant asked{item};
    bool resolved = false;
    if (IsMediaAccepted(media, item))
    {
      item["media"] = std::string{KODI::MEDIA::NameOf(media)};
      // FillFileItemList reports a non-empty list, not whether this item resolved
      const int before = items.Size();
      FillFileItemList(item, items);
      resolved = items.Size() > before;
    }
    if (resolved)
      continue;

    CVariant diagnosis;
    const JSONRPC_STATUS diagnosed = DiagnoseUnresolvedItem(asked, diagnosis);
    unresolved.push_back(UnresolvedEntry(asked, diagnosis));
    // a reference that has gone outranks a malformed item
    if (failure.isNull() || (nothingAdded == InvalidParams && diagnosed != InvalidParams))
    {
      nothingAdded = diagnosed;
      failure = diagnosis;
    }
  }
  return nothingAdded;
}

JSONRPC_STATUS CPlaylistOperations::GetPlaylists(const CVariant& parameterObject, CVariant& result)
{
  result = CVariant(CVariant::VariantTypeArray);
  for (const PublishedPlayList& playList : PUBLISHED_PLAYLISTS)
  {
    CVariant entry(CVariant::VariantTypeObject);
    entry["playlist"] = std::string{playList.name};
    entry["type"] = std::string{playList.name};
    result.append(entry);
  }
  return OK;
}

JSONRPC_STATUS CPlaylistOperations::GetProperties(const CVariant& parameterObject, CVariant& result)
{
  const auto playLists{CServiceBroker::GetPlayLists()};
  const PublishedPlayList* playList = NamedIn(parameterObject);
  return GetNamedProperties(
      parameterObject, result,
      [&](const std::string& property, CVariant& value) -> JSONRPC_STATUS
      {
        if (property == "type")
        {
          value = playList ? std::string{playList->name} : "unknown";
        }
        else if (property == "size")
        {
          if (playList && playList->type)
          {
            value = playLists->GetPlayList(*playList->type).Size();
          }
          else if (playList)
          {
            value = std::max(CServiceBroker::GetSlideShowDelegator().NumSlides(), 0);
          }
          else
          {
            value = 0;
          }
        }
        else if (property == "shuffled")
        {
          if (playList && playList->type)
          {
            value = playLists->IsShuffled(*playList->type);
          }
          else
          {
            value = playList && CServiceBroker::GetSlideShowDelegator().IsShuffled();
          }
        }
        else if (property == "repeat")
        {
          value = std::string{playList && playList->type
                                  ? PLAYLIST::NameOf(playLists->GetRepeat(*playList->type))
                                  : PLAYLIST::NameOf(PLAYLIST::Repeat::Off)};
        }
        else
        {
          return InvalidParams;
        }
        return OK;
      });
}

JSONRPC_STATUS CPlaylistOperations::GetItems(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = NamedIn(parameterObject);

  CFileItemList list;
  if (playList && playList->type)
  {
    // copies, so that filling in details for the reply leaves the playlist's own items alone
    const PLAYLIST::CPlayList& source =
        CServiceBroker::GetPlayLists()->GetPlayList(*playList->type);
    const std::vector<PLAYLIST::PlayListEntry> entries = source.GetEntries();
    for (int position = 0; position < static_cast<int>(entries.size()); ++position)
    {
      auto item = std::make_shared<CFileItem>(*entries[position].item);
      const int displayOrder = source.GetPlayOrderPosition(entries[position].id);
      item->SetProperty(ITEM::PROPERTY::PLAYLIST_POSITION, position);
      item->SetProperty(ITEM::PROPERTY::PLAYLIST_DISPLAY_ORDER,
                        displayOrder < 0 ? position : displayOrder);
      list.Add(std::move(item));
    }
  }
  else if (playList)
  {
    CServiceBroker::GetSlideShowDelegator().GetSlideShowContents(list);
    for (int position = 0; position < list.Size(); ++position)
    {
      list[position]->SetProperty(ITEM::PROPERTY::PLAYLIST_POSITION, position);
      list[position]->SetProperty(ITEM::PROPERTY::PLAYLIST_DISPLAY_ORDER, position);
    }
  }

  HandleFileItemList("id", true, "items", list, parameterObject, result);

  return OK;
}

JSONRPC_STATUS CPlaylistOperations::Add(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = NamedIn(parameterObject);
  if (!playList)
    return InvalidParams;

  CFileItemList list;
  CVariant unresolved{CVariant::VariantTypeArray};
  CVariant failure;
  JSONRPC_STATUS nothingAdded =
      ReadItems(playList->media, parameterObject["item"], list, unresolved, failure);

  int added = 0;
  if (playList->type)
  {
    CServiceBroker::GetPlayLists()->Queue(*playList->type, list,
                                          CApplicationPlayLists::Placement::End);
    added = list.Size();
  }
  else
  {
    CSlideShowDelegator& slideShow = CServiceBroker::GetSlideShowDelegator();
    for (const auto& item : list)
    {
      CPictureInfoTag picture;
      if (!picture.Load(item->GetPath()))
      {
        // the file resolved but holds no picture, which the item parameter cannot express
        CVariant asked{CVariant::VariantTypeObject};
        asked["file"] = item->GetPath();
        CVariant diagnosis;
        const JSONRPC_STATUS diagnosed =
            Fail(diagnosis, InvalidParams, Reason::NotPlayable, Target("file", asked["file"]));
        unresolved.push_back(UnresolvedEntry(asked, diagnosis));
        if (failure.isNull())
        {
          nothingAdded = diagnosed;
          failure = diagnosis;
        }
        continue;
      }
      *item->GetPictureInfoTag() = picture;
      slideShow.Add(item.get());
      ++added;
    }
  }

  if (added == 0)
  {
    result = failure;
    return nothingAdded;
  }

  result["added"] = added;
  result["unresolved"] = unresolved;
  return OK;
}

JSONRPC_STATUS CPlaylistOperations::Insert(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = nullptr;
  if (const JSONRPC_STATUS status = FindEditable(parameterObject, result, playList); status != OK)
    return status;

  CFileItemList list;
  CVariant unresolved{CVariant::VariantTypeArray};
  CVariant failure;
  const JSONRPC_STATUS nothingAdded =
      ReadItems(playList->media, parameterObject["item"], list, unresolved, failure);
  if (list.IsEmpty())
  {
    result = failure;
    return nothingAdded;
  }

  CServiceBroker::GetPlayLists()->Insert(*playList->type, list,
                                         static_cast<int>(parameterObject["position"].asInteger()));
  result["added"] = list.Size();
  result["unresolved"] = unresolved;
  return OK;
}

JSONRPC_STATUS CPlaylistOperations::SetShuffle(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = NamedIn(parameterObject);
  if (!playList)
    return InvalidParams;

  const CVariant& shuffle = parameterObject["shuffle"];
  if (playList->type)
    return ApplyShuffle(*playList->type, shuffle);
  if (!CServiceBroker::GetSlideShowDelegator().IsPlaying())
    return Fail(result, FailedToExecute, Reason::NothingPlaying, PlayListTarget(*playList));

  return ShuffleSlideshow(shuffle, result);
}

JSONRPC_STATUS CPlaylistOperations::SetRepeat(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = nullptr;
  if (const JSONRPC_STATUS status = FindEditable(parameterObject, result, playList); status != OK)
    return status;

  return ApplyRepeat(*playList->type, parameterObject["repeat"]);
}

JSONRPC_STATUS CPlaylistOperations::Remove(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = nullptr;
  if (const JSONRPC_STATUS status = FindEditable(parameterObject, result, playList); status != OK)
    return status;

  const int position = static_cast<int>(parameterObject["position"].asInteger());
  return CServiceBroker::GetPlayLists()->Remove(*playList->type, position) ? ACK : InvalidParams;
}

JSONRPC_STATUS CPlaylistOperations::Clear(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = NamedIn(parameterObject);
  if (playList && playList->type)
  {
    CServiceBroker::GetPlayLists()->Clear(*playList->type);
  }
  else if (playList)
  {
    //! @todo Stop should be a delegator method to avoid GUI coupling! Same goes for other player
    //! controls.
    CServiceBroker::GetAppMessenger()->PostMsg(
        TMSG_GUI_ACTION, WINDOW_SLIDESHOW, -1,
        TransferToMessenger(std::make_unique<CAction>(ACTION_STOP)));
    CServiceBroker::GetSlideShowDelegator().Reset();
  }

  return ACK;
}

JSONRPC_STATUS CPlaylistOperations::Swap(const CVariant& parameterObject, CVariant& result)
{
  const PublishedPlayList* playList = nullptr;
  if (const JSONRPC_STATUS status = FindEditable(parameterObject, result, playList); status != OK)
    return status;

  CServiceBroker::GetPlayLists()->Swap(*playList->type,
                                       static_cast<int>(parameterObject["position1"].asInteger()),
                                       static_cast<int>(parameterObject["position2"].asInteger()));
  return ACK;
}
