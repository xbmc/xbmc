/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItemHandler.h"
#include "JSONRPC.h"
#include "utils/Artwork.h"
#include "utils/DatabaseUtils.h"
#include "video/VideoDatabase.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

class CFileItem;
class CFileItemList;
class CVariant;

namespace JSONRPC
{
//! The kinds of item the video library holds
enum class VideoKind
{
  Movie,
  Set,
  TVShow,
  Season,
  Episode,
  MusicVideo,
};

class CVideoLibrary : public CFileItemHandler
{
public:
  //! Whether the library holds items of \p type
  static bool IsItemKind(KODI::MEDIA::TYPE type);

  //! The query over one kind's items
  static JSONRPC_STATUS GetItems(const CVariant& parameterObject, CVariant& result);

  //! A list method: the query over \p Kind with the listing \p From
  template<VideoKind Kind, Listing From = Listing::All>
  static JSONRPC_STATUS List(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetItemProperties(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetItemProperties(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS AddItem(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS GetGenres(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetTags(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetAvailableArtTypes(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetAvailableArt(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS Refresh(const CVariant& parameterObject, CVariant& result);

  //! Deprecated in favour of Refresh, which also reaches movie sets and seasons: refreshes the
  //! item of \p Kind that its kind's id parameter names
  template<VideoKind Kind>
  static JSONRPC_STATUS RefreshKind(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS RefreshContentGeometry(const CVariant& parameterObject, CVariant& result);

  //! Removes the item of \p Kind that its kind's id parameter names
  template<VideoKind Kind>
  static JSONRPC_STATUS RemoveKind(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS Scan(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetSourceContent(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS Export(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS Clean(const CVariant& parameterObject, CVariant& result);

  /*!
   \brief Describes \p item from the video library entry at \p strFilename
   \param videoDatabase An open connection to ask, or nullptr to open one for the call
   */
  static bool FillFileItem(const std::string& strFilename,
                           std::shared_ptr<CFileItem>& item,
                           CVideoDatabase* videoDatabase = nullptr);
  static bool FillFileItemList(const CVariant& parameterObject, CFileItemList& list);

  /*!
   \brief Reads the play count, last played date and resume point \p properties set
   \return InvalidParams for a lastPlayed that is neither empty nor a date and time
   */
  static JSONRPC_STATUS ReadPlayState(const CVariant& properties,
                                      CVideoDatabase::PlayStateEdit& playState);

protected:
  //! What a Set*Details call changes about an item's artwork, and which details it names
  struct DetailsEdit
  {
    KODI::ART::Artwork artwork;
    std::set<std::string, std::less<>> removedArtwork;
    std::set<std::string, std::less<>> updatedDetails;
  };

  //! Applies the caller's edit to \p details and to the item's stored artwork.
  static DetailsEdit EditDetails(const CVariant& parameterObject, CVideoInfoTag& details);
  static void UpdateVideoTag(const CVariant& parameterObject,
                             CVideoInfoTag& details,
                             KODI::ART::Artwork& artwork,
                             std::set<std::string, std::less<>>& removedArtwork,
                             std::set<std::string, std::less<>>& updatedDetails);

public:
  /*! \brief Provided the JSON-RPC parameter object compute the VideoDbDetails mask
    * \param parameterObject the JSON parameter mask
    * \return the mask value for the requested properties
    */
  static int GetDetailsFromJsonParameters(const CVariant& parameterObject);

private:
  /*!
     \brief Lists the items of \p kind that \p listing selects
     \param parameterObject The caller's properties, limits, sort and filter, and the show and
     season an episode or season list is narrowed to
     */
  static JSONRPC_STATUS Query(VideoKind kind,
                              Listing listing,
                              const CVariant& parameterObject,
                              CVariant& result);

  //! Answers the \p fields of the item of \p kind with \p id
  static JSONRPC_STATUS ReadItem(VideoKind kind,
                                 int id,
                                 const CVariant& fields,
                                 CVideoDatabase& videodatabase,
                                 CVariant& result);

  //! ReadItem, on a connection of its own
  static JSONRPC_STATUS ReadItemOwnConnection(VideoKind kind,
                                              int id,
                                              const CVariant& fields,
                                              CVariant& result);

  static int RequiresAdditionalDetails(KODI::MEDIA::TYPE mediaType,
                                       const CVariant& parameterObject);
  static JSONRPC_STATUS HandleItems(const char* idProperty,
                                    CFileItemList& items,
                                    const CVariant& parameterObject,
                                    CVariant& result,
                                    bool limit = true);
  static JSONRPC_STATUS RemoveVideo(VideoKind kind, const CVariant& parameterObject);
  static JSONRPC_STATUS RefreshById(VideoKind kind,
                                    const CVariant& parameterObject,
                                    CVariant& result);

  enum class Facet
  {
    GENRES,
    TAGS,
  };

  //! GetGenres and GetTags: the \p facet of the items of the type the caller named
  static JSONRPC_STATUS GetFacet(Facet facet, const CVariant& parameterObject, CVariant& result);

  /*! \brief Queues a refresh of the item of \p kind with \p id
     \param target The item as the caller named it, for a failure to name
     */
  static JSONRPC_STATUS RefreshVideo(VideoKind kind,
                                     int id,
                                     const CVariant& target,
                                     const CVariant& parameterObject,
                                     CVariant& result);

  /*! \brief Looks up the item of \p kind with \p id, with all its details, into \p item
     \param target The item as the caller named it, for a failure to name
     */
  static JSONRPC_STATUS ResolveItem(
      VideoKind kind, int id, const CVariant& target, CFileItem& item, CVariant& result);
  static void UpdateVideoTagField(const CVariant& parameterObject,
                                  const std::string& fieldName,
                                  std::string_view detail,
                                  std::vector<std::string>& fieldValue,
                                  std::set<std::string, std::less<>>& updatedDetails);
};

template<VideoKind Kind, Listing From>
JSONRPC_STATUS CVideoLibrary::List(const CVariant& parameterObject, CVariant& result)
{
  return Query(Kind, From, parameterObject, result);
}

template<VideoKind Kind>
JSONRPC_STATUS CVideoLibrary::RefreshKind(const CVariant& parameterObject, CVariant& result)
{
  return RefreshById(Kind, parameterObject, result);
}

template<VideoKind Kind>
JSONRPC_STATUS CVideoLibrary::RemoveKind(const CVariant& parameterObject, CVariant& result)
{
  return RemoveVideo(Kind, parameterObject);
}
} // namespace JSONRPC
