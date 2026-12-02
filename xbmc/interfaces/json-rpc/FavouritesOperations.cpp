/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FavouritesOperations.h"

#include "ServiceBroker.h"
#include "favourites/FavouritesService.h"
#include "favourites/FavouritesURL.h"
#include "guilib/WindowIDs.h"
#include "input/WindowTranslator.h"
#include "utils/ArtTypes.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace JSONRPC;

namespace JSONRPC
{
namespace
{
struct FavouriteType
{
  CFavouritesURL::Action action;
  std::string_view name;
};

//! The types of favourite a client names, by the action each runs; any other is "unknown"
constexpr std::array<FavouriteType, 4> FAVOURITE_TYPES{{
    {CFavouritesURL::Action::ACTIVATE_WINDOW, "window"},
    {CFavouritesURL::Action::PLAY_MEDIA, "media"},
    {CFavouritesURL::Action::RUN_SCRIPT, "script"},
    {CFavouritesURL::Action::START_ANDROID_ACTIVITY, "androidApp"},
}};

std::optional<std::string_view> NameOf(CFavouritesURL::Action action)
{
  const auto type = std::ranges::find(FAVOURITE_TYPES, action, &FavouriteType::action);
  if (type == FAVOURITE_TYPES.end())
  {
    return std::nullopt;
  }
  return type->name;
}

std::optional<CFavouritesURL::Action> ActionFromName(std::string_view name)
{
  const auto type = std::ranges::find(FAVOURITE_TYPES, name, &FavouriteType::name);
  if (type == FAVOURITE_TYPES.end())
  {
    return std::nullopt;
  }
  return type->action;
}
} // unnamed namespace
} // namespace JSONRPC

JSONRPC_STATUS CFavouritesOperations::GetFavourites(const CVariant& parameterObject,
                                                    CVariant& result)
{
  CFileItemList favourites;
  CServiceBroker::GetFavouritesService().GetAll(favourites);

  std::string type = !parameterObject["type"].isNull() ? parameterObject["type"].asString() : "";

  std::set<std::string> fields{RequestedFields(parameterObject)};

  for (const auto& item : favourites)
  {
    CVariant object;

    const CFavouritesURL url(item->GetPath());
    if (!url.IsValid())
      continue;

    const CFavouritesURL::Action function = url.GetAction();

    object["title"] = item->GetLabel();
    if (fields.contains("thumbnail"))
      object["thumbnail"] = item->GetArt(KODI::ART::TYPE::THUMB);

    const std::optional<std::string_view> typeName = NameOf(function);
    object["type"] = std::string{typeName.value_or("unknown")};
    if (function == CFavouritesURL::Action::ACTIVATE_WINDOW)
    {
      if (fields.contains("window"))
      {
        object["window"] = CWindowTranslator::TranslateWindow(url.GetWindowID());
      }
      if (fields.contains("windowParameter"))
      {
        object["windowParameter"] = url.GetTarget();
      }
    }
    else if (typeName && fields.contains("path"))
    {
      object["path"] = url.GetTarget();
    }

    if (type.empty() || type.compare(object["type"].asString()) == 0)
      result["favourites"].append(object);
  }

  int start, end;
  HandleLimits(parameterObject, result, result["favourites"].size(), start, end);

  return OK;
}

JSONRPC_STATUS CFavouritesOperations::AddFavourite(const CVariant& parameterObject,
                                                   CVariant& result)
{
  const std::optional<CFavouritesURL::Action> action =
      ActionFromName(parameterObject["type"].asString());
  if (!action)
  {
    return InvalidParams;
  }

  if (*action != CFavouritesURL::Action::ACTIVATE_WINDOW &&
      !ParameterNotNull(parameterObject, "path"))
  {
    result["method"] = "Favourites.AddFavourite";
    result["stack"]["message"] = "Missing parameter";
    result["stack"]["name"] = "path";
    result["stack"]["type"] = "string";
    return InvalidParams;
  }

  if (*action == CFavouritesURL::Action::ACTIVATE_WINDOW &&
      !ParameterNotNull(parameterObject, "window"))
  {
    result["method"] = "Favourites.AddFavourite";
    result["stack"]["message"] = "Missing parameter";
    result["stack"]["name"] = "window";
    result["stack"]["type"] = "string";
    return InvalidParams;
  }

  std::string title = parameterObject["title"].asString();
  std::string path = parameterObject["path"].asString();

  CFileItem item;
  int contextWindow = 0;
  if (*action == CFavouritesURL::Action::ACTIVATE_WINDOW)
  {
    item = CFileItem(parameterObject["windowParameter"].asString(), true);
    contextWindow = CWindowTranslator::TranslateWindow(parameterObject["window"].asString());
    if (contextWindow == WINDOW_INVALID)
      return InvalidParams;
  }
  else if (*action == CFavouritesURL::Action::RUN_SCRIPT)
  {
    if (!URIUtils::IsScript(path))
      path = "script://" + path;
    item = CFileItem(path, false);
  }
  else if (*action == CFavouritesURL::Action::START_ANDROID_ACTIVITY)
  {
    if (!URIUtils::IsAndroidApp(path))
      path = "androidapp://" + path;
    item = CFileItem(path, false);
  }
  else
  {
    item = CFileItem(path, false);
  }

  item.SetLabel(title);
  if (ParameterNotNull(parameterObject,"thumbnail"))
    item.SetArt(KODI::ART::TYPE::THUMB, parameterObject["thumbnail"].asString());

  if (CServiceBroker::GetFavouritesService().AddOrRemove(item, contextWindow))
    return ACK;
  else
    return FailedToExecute;
}
