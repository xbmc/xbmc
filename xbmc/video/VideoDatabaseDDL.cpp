/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "video/VideoDatabaseDDL.h"

#include "ServiceBroker.h"
#include "media/MediaType.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "video/Bookmark.h"
#include "video/VideoDatabaseColumns.h"
#include "video/VideoManagerTypes.h"

using namespace KODI::DATABASE;
using KODI::MEDIA::NameOf;

void CVideoDatabaseDDL::InitializeVideoVersionTypeTable(CDatabase& db)
{
  assert(db.InTransaction());

  try
  {
    for (int id = VIDEO_VERSION_ID_BEGIN; id <= VIDEO_VERSION_ID_END; ++id)
    {
      // Exclude removed pre-populated "quality" values
      if (id == 40405 || (id >= 40418 && id <= 40430))
        continue;
      if (id >= VIDEO_EXTRA_NAME_ID_BEGIN && id <= VIDEO_EXTRA_NAME_ID_END)
        continue;

      const VideoAssetType assetType{id >= VIDEO_EXTRA_ID_BEGIN && id <= VIDEO_EXTRA_ID_END
                                         ? VideoAssetType::EXTRA
                                         : VideoAssetType::VERSION};
      const std::string& type{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id)};
      db.ExecuteQuery(db.PrepareSQL(
          "INSERT INTO videoversiontype (id, name, owner, itemType) VALUES(%i, '%s', %i, %i)", id,
          type.c_str(), VideoAssetTypeOwner::SYSTEM, assetType));
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    throw;
  }
}

void CVideoDatabaseDDL::CreateTables(CDatabase& db)
{
  CLog::Log(LOGINFO, "create bookmark table");
  db.ExecuteQuery(
      "CREATE TABLE bookmark ( idBookmark integer primary key, idFile integer, "
      "timeInSeconds double, totalTimeInSeconds double, thumbNailImage text, player text, "
      "playerState text, type integer, idVersion integer)\n");

  CLog::Log(LOGINFO, "create settings table");
  db.ExecuteQuery(
      "CREATE TABLE settings ( idFile integer, Deinterlace bool,"
      "ViewMode integer, PixelRatio float, VerticalShift float, AudioStream "
      "integer, SubtitleStream integer,"
      "SubtitleDelay float, SubtitlesOn bool, Brightness float, Contrast float, Gamma float,"
      "VolumeAmplification float, AudioDelay float, ResumeTime integer,"
      "Sharpness float, NoiseReduction float, NonLinStretch bool, PostProcess bool,"
      "ScalingMethod integer, DeinterlaceMode integer, StereoMode integer, StereoInvert bool, "
      "VideoStream integer,"
      "TonemapMethod integer, TonemapParam float, Orientation integer, CenterMixLevel integer, "
      "Hue float, Saturation float,"
      "DeclaredAspect float, DeclaredOn text, DetectedWhenDeclared float, idVersion integer)\n");

  CLog::Log(LOGINFO, "create stacktimes table");
  db.ExecuteQuery("CREATE TABLE stacktimes (idFile integer, times text)\n");

  CLog::Log(LOGINFO, "create genre table");
  db.ExecuteQuery("CREATE TABLE genre ( genre_id integer primary key AUTOINCREMENT, name TEXT)\n");
  db.ExecuteQuery("CREATE TABLE genre_link (genre_id integer, media_id integer, media_type TEXT)");

  CLog::Log(LOGINFO, "create country table");
  db.ExecuteQuery("CREATE TABLE country ( country_id integer primary key, name TEXT)");
  db.ExecuteQuery(
      "CREATE TABLE country_link (country_id integer, media_id integer, media_type TEXT)");

  CLog::Log(LOGINFO, "create movie table");
  std::string columns =
      "CREATE TABLE movie ( idMovie integer primary key AUTOINCREMENT, idFile integer";

  for (int i = 0; i < VIDEODB_MAX_COLUMNS; i++)
    columns += StringUtils::Format(",c{:02} text", i);

  columns += ", idSet integer, userrating integer, premiered text, originalLanguage text)";
  db.ExecuteQuery(columns);

  CLog::Log(LOGINFO, "create actor table");
  db.ExecuteQuery("CREATE TABLE actor ( actor_id INTEGER PRIMARY KEY, name TEXT, art_urls TEXT )");
  db.ExecuteQuery(
      "CREATE TABLE actor_link(actor_id INTEGER, media_id INTEGER, media_type TEXT, role "
      "TEXT, cast_order INTEGER)");
  db.ExecuteQuery(
      "CREATE TABLE director_link(actor_id INTEGER, media_id INTEGER, media_type TEXT)");
  db.ExecuteQuery("CREATE TABLE writer_link(actor_id INTEGER, media_id INTEGER, media_type TEXT)");

  CLog::Log(LOGINFO, "create path table");
  db.ExecuteQuery(
      "CREATE TABLE path ( idPath integer primary key, strPath text, strContent text, strScraper "
      "text, strHash text, scanRecursive integer, useFolderNames bool, strSettings text, noUpdate "
      "bool, exclude bool, allAudio bool, dateAdded text, idParentPath integer)");

  CLog::Log(LOGINFO, "create files table");
  db.ExecuteQuery(
      "CREATE TABLE files ( idFile integer primary key, idPath integer, strFilename text, "
      "playCount integer, lastPlayed text, dateAdded text)");

  CLog::Log(LOGINFO, "create tvshow table");
  columns = "CREATE TABLE tvshow ( idShow integer primary key AUTOINCREMENT";

  for (int i = 0; i < VIDEODB_MAX_COLUMNS; i++)
    columns += StringUtils::Format(",c{:02} text", i);

  columns += ", userrating INTEGER, duration INTEGER, originalLanguage TEXT, tagLine TEXT)";
  db.ExecuteQuery(columns);

  CLog::Log(LOGINFO, "create episode table");
  columns = "CREATE TABLE episode ( idEpisode integer primary key AUTOINCREMENT, idFile integer";
  for (int i = 0; i < VIDEODB_MAX_COLUMNS; i++)
  {
    std::string column;
    if (i == VIDEODB_ID_EPISODE_SEASON || i == VIDEODB_ID_EPISODE_EPISODE)
      column = StringUtils::Format(",c{:02} varchar(24)", i);
    else
      column = StringUtils::Format(",c{:02} text", i);

    columns += column;
  }
  columns += ", idShow integer, userrating integer, idSeason integer)";
  db.ExecuteQuery(columns);

  CLog::Log(LOGINFO, "create tvshowlinkpath table");
  db.ExecuteQuery("CREATE TABLE tvshowlinkpath (idShow integer, idPath integer)\n");

  CLog::Log(LOGINFO, "create movielinktvshow table");
  db.ExecuteQuery("CREATE TABLE movielinktvshow ( idMovie integer, IdShow integer)\n");

  CLog::Log(LOGINFO, "create studio table");
  db.ExecuteQuery("CREATE TABLE studio ( studio_id integer primary key, name TEXT)\n");
  db.ExecuteQuery(
      "CREATE TABLE studio_link (studio_id integer, media_id integer, media_type TEXT)");

  CLog::Log(LOGINFO, "create musicvideo table");
  columns = "CREATE TABLE musicvideo ( idMVideo integer primary key AUTOINCREMENT, idFile integer";
  for (int i = 0; i < VIDEODB_MAX_COLUMNS; i++)
    columns += StringUtils::Format(",c{:02} text", i);

  columns += ", userrating integer, premiered text)";
  db.ExecuteQuery(columns);

  CLog::Log(LOGINFO, "create streaminfo table");
  db.ExecuteQuery(
      "CREATE TABLE streamdetails (idFile integer, iStreamType integer, "
      "strVideoCodec text, fVideoAspect float, iVideoWidth integer, iVideoHeight integer, "
      "strAudioCodec text, iAudioChannels integer, strAudioLanguage text, "
      "strSubtitleLanguage text, iVideoDuration integer, strStereoMode text, "
      "strVideoLanguage text, strHdrType text, strHdrDetail text, iSource integer, iVersion "
      "integer, iFlags integer, idVersion integer)");

  CLog::Log(LOGINFO, "create sets table");
  db.ExecuteQuery("CREATE TABLE `sets` ( idSet integer primary key AUTOINCREMENT, strSet text, "
                  "strOverview text, "
                  "strOriginalSet text, strSortSet text)");

  CLog::Log(LOGINFO, "create seasons table");
  db.ExecuteQuery(
      "CREATE TABLE seasons ( idSeason integer primary key AUTOINCREMENT, idShow integer, season "
      "integer, name text, userrating integer, plot TEXT)");

  CLog::Log(LOGINFO, "create art table");
  db.ExecuteQuery("CREATE TABLE art(art_id INTEGER PRIMARY KEY, media_id INTEGER, media_type TEXT, "
                  "type TEXT, url TEXT)");

  CLog::Log(LOGINFO, "create tag table");
  db.ExecuteQuery("CREATE TABLE tag (tag_id integer primary key AUTOINCREMENT, name TEXT)");
  db.ExecuteQuery("CREATE TABLE tag_link (tag_id integer, media_id integer, media_type TEXT)");

  CLog::Log(LOGINFO, "create rating table");
  db.ExecuteQuery(
      "CREATE TABLE rating (rating_id INTEGER PRIMARY KEY, media_id INTEGER, media_type "
      "TEXT, rating_type TEXT, rating FLOAT, votes INTEGER)");

  CLog::Log(LOGINFO, "create uniqueid table");
  db.ExecuteQuery("CREATE TABLE uniqueid (uniqueid_id INTEGER PRIMARY KEY, media_id INTEGER, "
                  "media_type TEXT, value TEXT, type TEXT)");

  CLog::Log(LOGINFO, "create videoversiontype table");
  db.ExecuteQuery(
      "CREATE TABLE videoversiontype (id INTEGER PRIMARY KEY, name TEXT, owner INTEGER, "
      "itemType INTEGER)");
  CLog::Log(LOGINFO, "populate videoversiontype table");
  InitializeVideoVersionTypeTable(db);

  CLog::Log(LOGINFO, "create videoversion table");
  // filePath holds the vfs path of the media item within its physical file (eg. a
  // bluray:// playlist or archive member), empty for plain files. It is empty rather
  // than NULL, so lookups by filePath match plain files.
  db.ExecuteQuery(
      "CREATE TABLE videoversion (idVersion INTEGER PRIMARY KEY, idFile INTEGER, idMedia INTEGER, "
      "media_type TEXT, itemType INTEGER, idType INTEGER, filePath TEXT, isDefault bool, "
      "playCount INTEGER, lastPlayed TEXT)");

  CreateContentGeometryTable(db);
}

void CVideoDatabaseDDL::CreateContentGeometryTable(CDatabase& db)
{
  CLog::Log(LOGINFO, "create contentgeometry table");

  db.ExecuteQuery("CREATE TABLE contentgeometry (idFile INTEGER PRIMARY KEY, aspects TEXT, "
                  "algorithmVersion INTEGER, fileSize BIGINT, fileMTime BIGINT)");
}

void CVideoDatabaseDDL::CreateLinkIndex(CDatabase& db, const std::string& table)
{
  db.ExecuteQuery(
      db.PrepareSQL("CREATE UNIQUE INDEX ix_%s_1 ON %s (name(255))", table.c_str(), table.c_str()));
  db.ExecuteQuery(
      db.PrepareSQL("CREATE UNIQUE INDEX ix_%s_link_1 ON %s_link (%s_id, media_type(20), media_id)",
                    table.c_str(), table.c_str(), table.c_str()));
  db.ExecuteQuery(db.PrepareSQL(
      "CREATE UNIQUE INDEX ix_%s_link_2 ON %s_link (media_id, media_type(20), %s_id) ",
      table.c_str(), table.c_str(), table.c_str()));
  db.ExecuteQuery(db.PrepareSQL("CREATE INDEX ix_%s_link_3 ON %s_link (media_type(20))",
                                table.c_str(), table.c_str()));
}

void CVideoDatabaseDDL::CreateForeignLinkIndex(CDatabase& db,
                                               const std::string& table,
                                               const std::string& foreignkey)
{
  db.ExecuteQuery(
      db.PrepareSQL("CREATE UNIQUE INDEX ix_%s_link_1 ON %s_link (%s_id, media_type(20), media_id)",
                    table.c_str(), table.c_str(), foreignkey.c_str()));
  db.ExecuteQuery(
      db.PrepareSQL("CREATE UNIQUE INDEX ix_%s_link_2 ON %s_link (media_id, media_type(20), %s_id)",
                    table.c_str(), table.c_str(), foreignkey.c_str()));
  db.ExecuteQuery(db.PrepareSQL("CREATE INDEX ix_%s_link_3 ON %s_link (media_type(20))",
                                table.c_str(), table.c_str()));
}

void CVideoDatabaseDDL::CreateIndices(CDatabase& db)
{
  /* indexes should be added on any columns that are used in     */
  /* a where or a join. primary key on a column is the same as a */
  /* unique index on that column, so there is no need to add any */
  /* index if no other columns are referred                      */

  /* order of indexes are important, for an index to be considered all  */
  /* columns up to the column in question have to have been specified   */
  /* select * from foolink where foo_id = 1, can not take               */
  /* advantage of a index that has been created on ( bar_id, foo_id )   */
  /* however an index on ( foo_id, bar_id ) will be considered for use  */

  CLog::Log(LOGINFO, "Creating video database indices");
  db.ExecuteQuery("CREATE INDEX ix_bookmark ON bookmark (idFile, type)");
  db.ExecuteQuery("CREATE INDEX ix_bookmark2 ON bookmark (idVersion, type)");
  db.ExecuteQuery("CREATE UNIQUE INDEX ix_settings ON settings ( idFile, idVersion )\n");
  db.ExecuteQuery("CREATE INDEX ix_settings_version ON settings (idVersion)");
  db.ExecuteQuery("CREATE UNIQUE INDEX ix_stacktimes ON stacktimes ( idFile )\n");
  db.ExecuteQuery("CREATE INDEX ix_path ON path ( strPath(255) )");
  db.ExecuteQuery("CREATE INDEX ix_path2 ON path ( idParentPath )");
  db.ExecuteQuery("CREATE INDEX ix_files ON files ( idPath, strFilename(255) )");

  db.ExecuteQuery("CREATE UNIQUE INDEX ix_movie_file_1 ON movie (idFile, idMovie)");
  db.ExecuteQuery("CREATE UNIQUE INDEX ix_movie_file_2 ON movie (idMovie, idFile)");

  db.ExecuteQuery("CREATE UNIQUE INDEX ix_tvshowlinkpath_1 ON tvshowlinkpath ( idShow, idPath )\n");
  db.ExecuteQuery("CREATE UNIQUE INDEX ix_tvshowlinkpath_2 ON tvshowlinkpath ( idPath, idShow )\n");
  db.ExecuteQuery(
      "CREATE UNIQUE INDEX ix_movielinktvshow_1 ON movielinktvshow ( idShow, idMovie)\n");
  db.ExecuteQuery(
      "CREATE UNIQUE INDEX ix_movielinktvshow_2 ON movielinktvshow ( idMovie, idShow)\n");

  db.ExecuteQuery("CREATE UNIQUE INDEX ix_episode_file_1 on episode (idEpisode, idFile)");
  db.ExecuteQuery("CREATE UNIQUE INDEX id_episode_file_2 on episode (idFile, idEpisode)");
  const std::string createColIndex =
      StringUtils::Format("CREATE INDEX ix_episode_season_episode on episode (c{:02}, c{:02})",
                          VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_EPISODE_EPISODE);
  db.ExecuteQuery(createColIndex);
  db.ExecuteQuery("CREATE INDEX ix_episode_show1 on episode(idEpisode,idShow)");
  db.ExecuteQuery("CREATE INDEX ix_episode_show2 on episode(idShow,idEpisode)");

  db.ExecuteQuery("CREATE UNIQUE INDEX ix_musicvideo_file_1 on musicvideo (idMVideo, idFile)");
  db.ExecuteQuery("CREATE UNIQUE INDEX ix_musicvideo_file_2 on musicvideo (idFile, idMVideo)");

  db.ExecuteQuery("CREATE INDEX ixMovieBasePath ON movie ( c23(12) )");
  db.ExecuteQuery("CREATE INDEX ixMusicVideoBasePath ON musicvideo ( c14(12) )");
  db.ExecuteQuery("CREATE INDEX ixEpisodeBasePath ON episode ( c19(12) )");

  db.ExecuteQuery("CREATE INDEX ix_streamdetails ON streamdetails (idFile)");
  db.ExecuteQuery("CREATE INDEX ix_streamdetails_version ON streamdetails (idVersion)");
  db.ExecuteQuery("CREATE INDEX ix_seasons ON seasons (idShow, season)");
  db.ExecuteQuery("CREATE INDEX ix_art ON art(media_id, media_type(20), type(20))");

  db.ExecuteQuery("CREATE INDEX ix_rating ON rating(media_id, media_type(20))");

  db.ExecuteQuery("CREATE INDEX ix_uniqueid1 ON uniqueid(media_id, media_type(20), type(20))");
  db.ExecuteQuery("CREATE INDEX ix_uniqueid2 ON uniqueid(media_type(20), value(20))");

  db.ExecuteQuery("CREATE UNIQUE INDEX ix_actor_1 ON actor (name(255))");
  db.ExecuteQuery("CREATE UNIQUE INDEX ix_actor_link_1 ON "
                  "actor_link (actor_id, media_type(20), media_id, role(255))");
  db.ExecuteQuery("CREATE INDEX ix_actor_link_2 ON "
                  "actor_link (media_id, media_type(20), actor_id)");
  db.ExecuteQuery("CREATE INDEX ix_actor_link_3 ON actor_link (media_type(20))");

  // not unique: MySQL would compare only the filePath prefix (and writers enforce
  // uniqueness of the full path themselves)
  db.ExecuteQuery("CREATE INDEX ix_videoversion_1 ON videoversion "
                  "(idFile, idMedia, media_type(20), filePath(255))");
  db.ExecuteQuery("CREATE INDEX ix_videoversion_2 ON videoversion (idMedia, media_type(20))");
  db.ExecuteQuery("CREATE INDEX ix_videoversion_3 ON videoversion (filePath(255))");

  db.ExecuteQuery(
      db.PrepareSQL("CREATE INDEX ix_movie_title ON movie (c%02d(255))", VIDEODB_ID_TITLE));

  db.ExecuteQuery(db.PrepareSQL("CREATE INDEX ix_tvshow_title ON tvshow (c%02d(255), c%02d(10))",
                                VIDEODB_ID_TV_TITLE, VIDEODB_ID_TV_PREMIERED));
}

void CVideoDatabaseDDL::CreateTriggers(CDatabase& db)
{
  CLog::Log(LOGINFO, "Creating video database triggers");
  db.ExecuteQuery("CREATE TRIGGER delete_movie AFTER DELETE ON movie FOR EACH ROW BEGIN "
                  "DELETE FROM genre_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM actor_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM director_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM studio_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM country_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM writer_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM movielinktvshow WHERE idMovie=old.idMovie; "
                  "DELETE FROM art WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM tag_link WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM rating WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM uniqueid WHERE media_id=old.idMovie AND media_type='movie'; "
                  "DELETE FROM bookmark WHERE idVersion IN "
                  "(SELECT idVersion FROM videoversion WHERE idFile=old.idFile AND "
                  "idMedia=old.idMovie AND media_type='movie' AND isDefault=1); "
                  "DELETE FROM streamdetails WHERE idVersion IN "
                  "(SELECT idVersion FROM videoversion WHERE idFile=old.idFile AND "
                  "idMedia=old.idMovie AND media_type='movie' AND isDefault=1); "
                  "DELETE FROM settings WHERE idVersion IN "
                  "(SELECT idVersion FROM videoversion WHERE idFile=old.idFile AND "
                  "idMedia=old.idMovie AND media_type='movie' AND isDefault=1); "
                  "DELETE FROM art WHERE media_type='videoversion' AND media_id IN "
                  "(SELECT idVersion FROM videoversion WHERE idFile=old.idFile AND "
                  "idMedia=old.idMovie AND media_type='movie' AND isDefault=1); "
                  "DELETE FROM videoversion WHERE idFile=old.idFile AND idMedia=old.idMovie AND "
                  "media_type='movie' AND isDefault=1; "
                  "END");
  db.ExecuteQuery("CREATE TRIGGER delete_tvshow AFTER DELETE ON tvshow FOR EACH ROW BEGIN "
                  "DELETE FROM actor_link WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM director_link WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM studio_link WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM tvshowlinkpath WHERE idShow=old.idShow; "
                  "DELETE FROM genre_link WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM movielinktvshow WHERE idShow=old.idShow; "
                  "DELETE FROM seasons WHERE idShow=old.idShow; "
                  "DELETE FROM art WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM tag_link WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM rating WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "DELETE FROM uniqueid WHERE media_id=old.idShow AND media_type='tvshow'; "
                  "END");
  db.ExecuteQuery(
      "CREATE TRIGGER delete_musicvideo AFTER DELETE ON musicvideo FOR EACH ROW BEGIN "
      "DELETE FROM actor_link WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM director_link WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM genre_link WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM studio_link WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM art WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM tag_link WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM uniqueid WHERE media_id=old.idMVideo AND media_type='musicvideo'; "
      "DELETE FROM bookmark WHERE idVersion IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idMVideo AND "
      "media_type='musicvideo'); "
      "DELETE FROM streamdetails WHERE idVersion IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idMVideo AND "
      "media_type='musicvideo'); "
      "DELETE FROM settings WHERE idVersion IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idMVideo AND "
      "media_type='musicvideo'); "
      "DELETE FROM art WHERE media_type='videoversion' AND media_id IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idMVideo AND "
      "media_type='musicvideo'); "
      "DELETE FROM videoversion WHERE idMedia=old.idMVideo AND media_type='musicvideo'; "
      "END");
  db.ExecuteQuery(
      "CREATE TRIGGER delete_episode AFTER DELETE ON episode FOR EACH ROW BEGIN "
      "DELETE FROM actor_link WHERE media_id=old.idEpisode AND media_type='episode'; "
      "DELETE FROM director_link WHERE media_id=old.idEpisode AND media_type='episode'; "
      "DELETE FROM writer_link WHERE media_id=old.idEpisode AND media_type='episode'; "
      "DELETE FROM art WHERE media_id=old.idEpisode AND media_type='episode'; "
      "DELETE FROM rating WHERE media_id=old.idEpisode AND media_type='episode'; "
      "DELETE FROM uniqueid WHERE media_id=old.idEpisode AND media_type='episode'; "
      "DELETE FROM bookmark WHERE idVersion IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idEpisode AND "
      "media_type='episode'); "
      "DELETE FROM streamdetails WHERE idVersion IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idEpisode AND "
      "media_type='episode'); "
      "DELETE FROM settings WHERE idVersion IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idEpisode AND "
      "media_type='episode'); "
      "DELETE FROM art WHERE media_type='videoversion' AND media_id IN "
      "(SELECT idVersion FROM videoversion WHERE idMedia=old.idEpisode AND "
      "media_type='episode'); "
      "DELETE FROM videoversion WHERE idMedia=old.idEpisode AND media_type='episode'; "
      "END");
  db.ExecuteQuery("CREATE TRIGGER delete_season AFTER DELETE ON seasons FOR EACH ROW BEGIN "
                  "DELETE FROM art WHERE media_id=old.idSeason AND media_type='season'; "
                  "END");
  db.ExecuteQuery("CREATE TRIGGER delete_set AFTER DELETE ON `sets` FOR EACH ROW BEGIN "
                  "DELETE FROM art WHERE media_id=old.idSet AND media_type='set'; "
                  "END");
  db.ExecuteQuery("CREATE TRIGGER delete_person AFTER DELETE ON actor FOR EACH ROW BEGIN "
                  "DELETE FROM art WHERE media_id=old.actor_id AND media_type IN "
                  "('actor','artist','writer','director'); "
                  "END");
  db.ExecuteQuery(
      "CREATE TRIGGER delete_tag AFTER DELETE ON tag_link FOR EACH ROW BEGIN "
      "DELETE FROM tag WHERE tag_id=old.tag_id AND tag_id NOT IN (SELECT DISTINCT tag_id "
      "FROM tag_link); "
      "END");
  db.ExecuteQuery("CREATE TRIGGER delete_file AFTER DELETE ON files FOR EACH ROW BEGIN "
                  "DELETE FROM bookmark WHERE idFile=old.idFile; "
                  "DELETE FROM settings WHERE idFile=old.idFile; "
                  "DELETE FROM stacktimes WHERE idFile=old.idFile; "
                  "DELETE FROM streamdetails WHERE idFile=old.idFile; "
                  "DELETE FROM art WHERE media_type='videoversion' AND media_id IN "
                  "(SELECT idVersion FROM videoversion WHERE idFile=old.idFile); "
                  "DELETE FROM videoversion WHERE idFile=old.idFile; "
                  "DELETE FROM contentgeometry WHERE idFile=old.idFile; "
                  "END");
  // The type of an extra other than a built-in one is the name of one extra, so goes with it
  const std::string deleteUnusedExtraType{db.PrepareSQL(
      "DELETE FROM videoversiontype WHERE id=old.idType AND itemType=%i AND owner<>%i "
      "AND id NOT IN (SELECT idType FROM videoversion); ",
      VideoAssetType::EXTRA, VideoAssetTypeOwner::SYSTEM)};
  db.ExecuteQuery(
      "CREATE TRIGGER delete_videoversion AFTER DELETE ON videoversion FOR EACH ROW BEGIN "
      "DELETE FROM art WHERE media_id=old.idVersion AND media_type='videoversion'; "
      "DELETE FROM bookmark WHERE idVersion=old.idVersion; "
      "DELETE FROM streamdetails WHERE idVersion=old.idVersion; "
      "DELETE FROM settings WHERE idVersion=old.idVersion; " +
      deleteUnusedExtraType + "END");
  db.ExecuteQuery("CREATE TRIGGER update_videoversion AFTER UPDATE ON videoversion FOR EACH ROW "
                  "BEGIN " +
                  deleteUnusedExtraType + "END");
}

/*!
 * \brief (Re)Create the generic database views for movies, tvshows, episodes and music videos
 * \param[in] db the database
 */
void CVideoDatabaseDDL::CreateViews(CDatabase& db)
{
  CLog::Log(LOGINFO, "create episode_view");
  const std::string episodeview = db.PrepareSQL(
      "CREATE VIEW episode_view AS SELECT "
      "  episode.*,"
      "  files.strFileName AS strFileName,"
      "  path.strPath AS strPath,"
      "  vv.playCount AS playCount,"
      "  vv.lastPlayed AS lastPlayed,"
      "  files.dateAdded AS dateAdded,"
      "  tvshow.c%02d AS strTitle,"
      "  tvshow.c%02d AS genre,"
      "  tvshow.c%02d AS studio,"
      "  tvshow.c%02d AS premiered,"
      "  tvshow.c%02d AS mpaa,"
      "  tvshow.originalLanguage, "
      "  bookmark.timeInSeconds AS resumeTimeInSeconds, "
      "  bookmark.totalTimeInSeconds AS totalTimeInSeconds, "
      "  bookmark.playerState AS playerState, "
      "  rating.rating AS rating, "
      "  rating.votes AS votes, "
      "  rating.rating_type AS rating_type, "
      "  uniqueid.value AS uniqueid_value, "
      "  uniqueid.type AS uniqueid_type, "
      "  epBookmark.idBookmark AS bookmarkId, "
      "  vv.filePath AS versionFilePath "
      "FROM episode"
      "  JOIN files ON"
      "    files.idFile=episode.idFile"
      "  JOIN tvshow ON"
      "    tvshow.idShow=episode.idShow"
      "  JOIN path ON"
      "    files.idPath=path.idPath"
      // once episodes can have several versions this join multiplies rows; it will then
      // need the default version flag or the version file path to disambiguate
      "  LEFT JOIN videoversion vv ON"
      "    vv.idFile=episode.idFile AND vv.idMedia=episode.idEpisode AND vv.media_type='episode'"
      "  LEFT JOIN bookmark ON"
      "    bookmark.idVersion=vv.idVersion AND bookmark.type=1"
      "  LEFT JOIN bookmark epBookmark ON"
      "    epBookmark.idVersion=vv.idVersion AND epBookmark.type=%i"
      "  LEFT JOIN rating ON"
      "    rating.rating_id=episode.c%02d"
      "  LEFT JOIN uniqueid ON"
      "    uniqueid.uniqueid_id=episode.c%02d",
      VIDEODB_ID_TV_TITLE, VIDEODB_ID_TV_GENRE, VIDEODB_ID_TV_STUDIOS, VIDEODB_ID_TV_PREMIERED,
      VIDEODB_ID_TV_MPAA, CBookmark::EPISODE, VIDEODB_ID_EPISODE_RATING_ID,
      VIDEODB_ID_EPISODE_IDENT_ID);
  db.ExecuteQuery(episodeview);

  CLog::Log(LOGINFO, "create tvshowcounts");
  const std::string tvshowcounts =
      db.PrepareSQL("CREATE VIEW tvshowcounts AS SELECT "
                    "      tvshow.idShow AS idShow,"
                    "      MAX(vv.lastPlayed) AS lastPlayed,"
                    "      NULLIF(COUNT(episode.c12), 0) AS totalCount,"
                    // NULLIF: watched means a positive count, not merely non-NULL
                    "      COUNT(NULLIF(vv.playCount, 0)) AS watchedcount,"
                    "      NULLIF(COUNT(DISTINCT(episode.c12)), 0) AS totalSeasons, "
                    "      MAX(files.dateAdded) as dateAdded, "
                    "      COUNT(bookmark.type) AS inProgressCount "
                    "    FROM tvshow"
                    "      LEFT JOIN episode ON"
                    "        episode.idShow=tvshow.idShow"
                    "      LEFT JOIN files ON"
                    "        files.idFile=episode.idFile "
                    "      LEFT JOIN videoversion vv ON"
                    "        vv.idFile=episode.idFile AND vv.idMedia=episode.idEpisode AND"
                    "        vv.media_type='episode' "
                    "      LEFT JOIN bookmark ON"
                    "        bookmark.idVersion=vv.idVersion AND bookmark.type=1 "
                    "GROUP BY tvshow.idShow");
  db.ExecuteQuery(tvshowcounts);

  CLog::Log(LOGINFO, "create tvshowlinkpath_minview");
  // This view only exists to workaround a limitation in MySQL <5.7 which is not able to
  // perform subqueries in joins.
  // Also, the correct solution is to remove the path information altogether, since a
  // TV series can always have multiple paths. It is used in the GUI at the moment, but
  // such usage should be removed together with this view and the path columns in tvshow_view.
  //!@todo Remove the hacky selection of a semi-random path for tvshows from the queries and UI
  const std::string tvshowlinkpathview =
      db.PrepareSQL("CREATE VIEW tvshowlinkpath_minview AS SELECT "
                    "  idShow, "
                    "  min(idPath) AS idPath "
                    "FROM tvshowlinkpath "
                    "GROUP BY idShow");
  db.ExecuteQuery(tvshowlinkpathview);

  CLog::Log(LOGINFO, "create tvshow_view");
  const std::string tvshowview =
      db.PrepareSQL("CREATE VIEW tvshow_view AS SELECT "
                    "  tvshow.*,"
                    "  path.idParentPath AS idParentPath,"
                    "  path.strPath AS strPath,"
                    "  tvshowcounts.dateAdded AS dateAdded,"
                    "  lastPlayed, totalCount, watchedcount, totalSeasons, "
                    "  rating.rating AS rating, "
                    "  rating.votes AS votes, "
                    "  rating.rating_type AS rating_type, "
                    "  uniqueid.value AS uniqueid_value, "
                    "  uniqueid.type AS uniqueid_type, "
                    "  tvshowcounts.inProgressCount AS inProgressCount "
                    "FROM tvshow"
                    "  LEFT JOIN tvshowlinkpath_minview ON "
                    "    tvshowlinkpath_minview.idShow=tvshow.idShow"
                    "  LEFT JOIN path ON"
                    "    path.idPath=tvshowlinkpath_minview.idPath"
                    "  INNER JOIN tvshowcounts ON"
                    "    tvshow.idShow = tvshowcounts.idShow "
                    "  LEFT JOIN rating ON"
                    "    rating.rating_id=tvshow.c%02d "
                    "  LEFT JOIN uniqueid ON"
                    "    uniqueid.uniqueid_id=tvshow.c%02d ",
                    VIDEODB_ID_TV_RATING_ID, VIDEODB_ID_TV_IDENT_ID);
  db.ExecuteQuery(tvshowview);

  CLog::Log(LOGINFO, "create season_view");
  const std::string seasonview = db.PrepareSQL(
      "CREATE VIEW season_view AS SELECT "
      "  seasons.idSeason AS idSeason,"
      "  seasons.idShow AS idShow,"
      "  seasons.season AS season,"
      "  seasons.name AS name,"
      "  seasons.userrating AS userrating,"
      "  tvshow_view.strPath AS strPath,"
      "  tvshow_view.c%02d AS showTitle,"
      "  tvshow_view.c%02d AS plot,"
      "  tvshow_view.c%02d AS premiered,"
      "  tvshow_view.c%02d AS genre,"
      "  tvshow_view.c%02d AS studio,"
      "  tvshow_view.c%02d AS mpaa,"
      "  count(DISTINCT episode.idEpisode) AS episodes,"
      "  count(NULLIF(vv.playCount, 0)) AS playCount,"
      "  min(episode.c%02d) AS aired, "
      "  count(bookmark.type) AS inProgressCount, "
      "  seasons.plot AS seasonPlot "
      "FROM seasons"
      "  JOIN tvshow_view ON"
      "    tvshow_view.idShow = seasons.idShow"
      "  JOIN episode ON"
      "    episode.idShow = seasons.idShow AND episode.c%02d = seasons.season"
      "  JOIN files ON"
      "    files.idFile = episode.idFile "
      "  LEFT JOIN videoversion vv ON"
      "    vv.idFile = episode.idFile AND vv.idMedia = episode.idEpisode AND"
      "    vv.media_type = 'episode' "
      "  LEFT JOIN bookmark ON"
      "    bookmark.idVersion = vv.idVersion AND bookmark.type = 1 "
      "GROUP BY seasons.idSeason,"
      "         seasons.idShow,"
      "         seasons.season,"
      "         seasons.name,"
      "         seasons.userrating,"
      "         tvshow_view.strPath,"
      "         tvshow_view.c%02d,"
      "         tvshow_view.c%02d,"
      "         tvshow_view.c%02d,"
      "         tvshow_view.c%02d,"
      "         tvshow_view.c%02d,"
      "         tvshow_view.c%02d,"
      "         seasons.plot ",
      VIDEODB_ID_TV_TITLE, VIDEODB_ID_TV_PLOT, VIDEODB_ID_TV_PREMIERED, VIDEODB_ID_TV_GENRE,
      VIDEODB_ID_TV_STUDIOS, VIDEODB_ID_TV_MPAA, VIDEODB_ID_EPISODE_AIRED,
      VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_TV_TITLE, VIDEODB_ID_TV_PLOT, VIDEODB_ID_TV_PREMIERED,
      VIDEODB_ID_TV_GENRE, VIDEODB_ID_TV_STUDIOS, VIDEODB_ID_TV_MPAA);
  db.ExecuteQuery(seasonview);

  CLog::Log(LOGINFO, "create musicvideo_view");
  db.ExecuteQuery(db.PrepareSQL("CREATE VIEW musicvideo_view AS SELECT"
                                "  musicvideo.*,"
                                "  files.strFileName as strFileName,"
                                "  path.strPath as strPath,"
                                "  vv.playCount as playCount,"
                                "  vv.lastPlayed as lastPlayed,"
                                "  files.dateAdded as dateAdded, "
                                "  bookmark.timeInSeconds AS resumeTimeInSeconds, "
                                "  bookmark.totalTimeInSeconds AS totalTimeInSeconds, "
                                "  bookmark.playerState AS playerState, "
                                "  uniqueid.value AS uniqueid_value, "
                                "  uniqueid.type AS uniqueid_type, "
                                "  vv.filePath AS versionFilePath "
                                "FROM musicvideo"
                                "  JOIN files ON"
                                "    files.idFile=musicvideo.idFile"
                                "  JOIN path ON"
                                "    path.idPath=files.idPath"
                                "  LEFT JOIN videoversion vv ON"
                                "    vv.idFile=musicvideo.idFile AND vv.idMedia=musicvideo.idMVideo"
                                "    AND vv.media_type='musicvideo'"
                                "  LEFT JOIN bookmark ON"
                                "    bookmark.idVersion=vv.idVersion AND bookmark.type=1"
                                "  LEFT JOIN uniqueid ON"
                                "    uniqueid.uniqueid_id=musicvideo.c%02d",
                                VIDEODB_ID_MUSICVIDEO_IDENT_ID));

  CLog::Log(LOGINFO, "create movie_view");

  const std::string movieview = db.PrepareSQL(
      "CREATE VIEW movie_view AS SELECT"
      "  movie.*,"
      "  `sets`.`strSet` AS strSet,"
      "  `sets`.`strOverview` AS strSetOverview,"
      "  `sets`.`strOriginalSet` as strOriginalSet,"
      "  `sets`.`strSortSet` AS strSetSortTitle,"
      "  files.strFileName AS strFileName,"
      "  path.strPath AS strPath,"
      "  vv.playCount AS playCount,"
      "  vv.lastPlayed AS lastPlayed, "
      "  files.dateAdded AS dateAdded, "
      "  bookmark.timeInSeconds AS resumeTimeInSeconds, "
      "  bookmark.totalTimeInSeconds AS totalTimeInSeconds, "
      "  bookmark.playerState AS playerState, "
      "  rating.rating AS rating, "
      "  rating.votes AS votes, "
      "  rating.rating_type AS rating_type, "
      "  uniqueid.value AS uniqueid_value, "
      "  uniqueid.type AS uniqueid_type, "
      "  EXISTS( "
      "    SELECT 1 "
      "    FROM  videoversion vv "
      "    WHERE vv.idMedia = movie.idMovie "
      "    AND   vv.media_type = '%s' "
      "    AND   vv.itemType = %i "
      "    AND   vv.isDefault = 0 "
      "  ) AS hasVideoVersions, "
      "  EXISTS( "
      "    SELECT 1 "
      "    FROM  videoversion vv "
      "    WHERE vv.idMedia = movie.idMovie "
      "    AND   vv.media_type = '%s' "
      "    AND   vv.itemType = %i "
      "  ) AS hasVideoExtras, "
      "  vv.isDefault AS isDefaultVersion, "
      "  vv.idFile AS videoVersionIdFile, "
      "  vvt.id AS videoVersionTypeId,"
      "  vvt.name AS videoVersionTypeName,"
      "  vvt.itemType AS videoVersionTypeItemType, "
      "  vv.idVersion AS videoVersionId, "
      "  vv.filePath AS versionFilePath "
      "FROM movie"
      "  LEFT JOIN `sets` ON"
      "    `sets`.idSet = movie.idSet"
      "  LEFT JOIN rating ON"
      "    rating.rating_id = movie.c%02d"
      "  LEFT JOIN uniqueid ON"
      "    uniqueid.uniqueid_id = movie.c%02d"
      "  LEFT JOIN videoversion vv ON"
      "    vv.idMedia = movie.idMovie AND vv.media_type = '%s' "
      "  JOIN videoversiontype vvt ON"
      "    vvt.id = vv.idType AND vvt.itemType = vv.itemType"
      "  JOIN files ON"
      "    files.idFile = vv.idFile"
      "  JOIN path ON"
      "    path.idPath = files.idPath"
      "  LEFT JOIN bookmark ON"
      "    bookmark.idVersion = vv.idVersion AND bookmark.type = 1",
      NameOf(KODI::MEDIA::TYPE::MOVIE).c_str(), VideoAssetType::VERSION,
      NameOf(KODI::MEDIA::TYPE::MOVIE).c_str(), VideoAssetType::EXTRA, VIDEODB_ID_RATING_ID,
      VIDEODB_ID_IDENT_ID, NameOf(KODI::MEDIA::TYPE::MOVIE).c_str());

  db.ExecuteQuery(movieview);
}

void CVideoDatabaseDDL::CreateAnalytics(CDatabase& db)
{
  CreateIndices(db);

  CLog::Log(LOGINFO, "Creating video database linked indices");
  CreateLinkIndex(db, "tag");
  CreateForeignLinkIndex(db, "director", "actor");
  CreateForeignLinkIndex(db, "writer", "actor");
  CreateLinkIndex(db, "studio");
  CreateLinkIndex(db, "genre");
  CreateLinkIndex(db, "country");

  CreateTriggers(db);

  CreateViews(db);
}
