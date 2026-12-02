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

#include <vector>

using namespace JSONRPC;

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

    if (function == CFavouritesURL::Action::ACTIVATE_WINDOW)
    {
      object["type"] = "window";
      if (fields.contains("window"))
      {
        object["window"] = CWindowTranslator::TranslateWindow(url.GetWindowID());
      }
      if (fields.contains("windowParameter"))
      {
        object["windowParameter"] = url.GetTarget();
      }
    }
    else if (function == CFavouritesURL::Action::PLAY_MEDIA)
    {
      object["type"] = "media";
      if (fields.contains("path"))
        object["path"] = url.GetTarget();
    }
    else if (function == CFavouritesURL::Action::RUN_SCRIPT)
    {
      object["type"] = "script";
      if (fields.contains("path"))
        object["path"] = url.GetTarget();
    }
    else if (function == CFavouritesURL::Action::START_ANDROID_ACTIVITY)
    {
      object["type"] = "androidApp";
      if (fields.contains("path"))
        object["path"] = url.GetTarget();
    }
    else
      object["type"] = "unknown";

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
  std::string type = parameterObject["type"].asString();

  if (type.compare("unknown") == 0)
    return InvalidParams;

  if ((type.compare("media") == 0 || type.compare("script") == 0 ||
       type.compare("androidApp") == 0) &&
      !ParameterNotNull(parameterObject, "path"))
  {
    result["method"] = "Favourites.AddFavourite";
    result["stack"]["message"] = "Missing parameter";
    result["stack"]["name"] = "path";
    result["stack"]["type"] = "string";
    return InvalidParams;
  }

  if (type.compare("window") == 0 && !ParameterNotNull(parameterObject, "window"))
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
  if (type.compare("window") == 0)
  {
    item = CFileItem(parameterObject["windowParameter"].asString(), true);
    contextWindow = CWindowTranslator::TranslateWindow(parameterObject["window"].asString());
    if (contextWindow == WINDOW_INVALID)
      return InvalidParams;
  }
  else if (type.compare("script") == 0)
  {
    if (!URIUtils::IsScript(path))
      path = "script://" + path;
    item = CFileItem(path, false);
  }
  else if (type.compare("androidApp") == 0)
  {
    if (!URIUtils::IsAndroidApp(path))
      path = "androidapp://" + path;
    item = CFileItem(path, false);
  }
  else if (type.compare("media") == 0)
  {
    item = CFileItem(path, false);
  }
  else
    return InvalidParams;

  item.SetLabel(title);
  if (ParameterNotNull(parameterObject,"thumbnail"))
    item.SetArt(KODI::ART::TYPE::THUMB, parameterObject["thumbnail"].asString());

  if (CServiceBroker::GetFavouritesService().AddOrRemove(item, contextWindow))
    return ACK;
  else
    return FailedToExecute;
}
