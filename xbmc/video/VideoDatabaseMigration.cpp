/*
 *  Copyright (C) 2025-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

/*
 *  Video Database migration code
 * 
 *  Dependency on external code must be minimized since the database migration code should provide
 *  identical results over time, regardless of changes in the dependencies.
 *  Examples of external changes: functional changes, bug fixes, constants value changes, ...
 */

#include "VideoDatabaseMigration.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "VideoDatabase.h"
#include "VideoDatabaseDDL.h"
#include "dbwrappers/dataset.h"
#include "filesystem/MultiPathDirectory.h"
#include "language/i18n/TableLanguageCodes.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <map>
#include <memory>
#include <ranges>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace dbiplus;
using namespace XFILE;

namespace KODI::DATABASE::MIGRATION
{
void InitializeVideoVersionTypeTableV123(CDatabase& db)
{
  assert(db.InTransaction());

  constexpr int VIDEO_VERSION_ID_BEGIN = 40400;
  constexpr int VIDEO_VERSION_ID_END = 40800;
  constexpr int VideoAssetTypeOwner_SYSTEM = 0;

  // The feature used localized text in the database. Avoiding the dependency on message
  // translation is not practical. Changes in translations will alter the outcome.

  try
  {
    for (int id = VIDEO_VERSION_ID_BEGIN; id <= VIDEO_VERSION_ID_END; ++id)
    {
      const std::string& type{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id)};
      db.ExecuteQuery(
          db.PrepareSQL("INSERT INTO videoversiontype (id, name, owner) VALUES(%i, '%s', %i)", id,
                        type.c_str(), VideoAssetTypeOwner_SYSTEM));
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    throw;
  }
}

static std::string LowerCaseEncodingV143(std::string_view in)
{
  std::string out;
  out.reserve(in.size());

  constexpr auto is_hex = [](char c) noexcept
  { return ('0' <= c && c <= '9') || ('a' <= c && c <= 'f') || ('A' <= c && c <= 'F'); };

  for (auto it = in.begin(); it != in.end(); ++it)
  {
    if (*it == '%' && std::ranges::distance(it, in.end()) > 2)
    {
      if (is_hex(it[1]) && is_hex(it[2]))
      {
        out += '%';
        out += StringUtils::ToLowerAscii(it[1]);
        out += StringUtils::ToLowerAscii(it[2]);
        std::ranges::advance(it, 2);
      }
      else
      {
        CLog::LogF(LOGDEBUG, "Invalid encoding in path {}", CURL::GetRedacted(std::string(in)));
        out += *it;
      }
    }
    else
      out += *it;
  }

  return out;
}

static std::string SanitiseUrlEncodingV147(const std::string& path)
{
  // Firstly look at encoded character capitalization.
  // Some providers (eg. vfs rar) return paths with %2F instead of %2f,
  // which causes problems when comparing paths.
  // This only applies to the hostname element of the url
  constexpr std::string_view PROTOCOL_SEP = "://";
  auto protocolEnd{path.find(PROTOCOL_SEP)};
  if (protocolEnd == std::string::npos)
    return path;

  protocolEnd += PROTOCOL_SEP.size();
  if (protocolEnd >= path.size())
    return path;

  auto hostEnd{path.find('/', protocolEnd)};
  if (hostEnd == std::string::npos)
    hostEnd = path.size();

  constexpr auto is_hex = [](char c) noexcept
  { return ('0' <= c && c <= '9') || ('a' <= c && c <= 'f') || ('A' <= c && c <= 'F'); };

  std::string out{path.substr(0, protocolEnd)};
  for (auto it = path.begin() + static_cast<long long>(protocolEnd);
       it != path.begin() + static_cast<long long>(hostEnd); ++it)
  {
    if (*it == '%' && std::ranges::distance(it, path.end()) > 2)
    {
      if (is_hex(it[1]) && is_hex(it[2]))
      {
        out += '%';
        out += StringUtils::ToLowerAscii(it[1]);
        out += StringUtils::ToLowerAscii(it[2]);
        std::ranges::advance(it, 2);
      }
      else
      {
        CLog::LogF(LOGDEBUG, "Invalid encoding in path {}", CURL::GetRedacted(std::string(path)));
        out += *it;
      }
    }
    else
      out += *it;
  }

  // In case addon (eg. vfs rar) returns malformed DOS paths (eg. c:/ and not c:\)
  // m_basePath is used to populate the VIDEODB_ID_BASEPATH column which in turn is used
  // by GetItemsByPath() to find items when browsing Video -> Files
  // Pattern for DOS drive letter path: "D:/" encoded as "D%3a%2f"
  constexpr std::string_view DOS_DRIVE_PATTERN = "%3a%2f";
  constexpr size_t DOS_DRIVE_PATTERN_LENGTH =
      DOS_DRIVE_PATTERN.length() + 1; // +1 for the drive letter
  if (out.size() >= DOS_DRIVE_PATTERN_LENGTH &&
      std::isalpha(static_cast<unsigned char>(out[protocolEnd])) &&
      out.compare(protocolEnd + 1, DOS_DRIVE_PATTERN.length(), DOS_DRIVE_PATTERN) == 0)
    StringUtils::Replace(out, "%2f", "%5c");

  out += path.substr(hostEnd);

  return out;
}

// Steps 123 to 131 use the itemType values introduced in v134 (version 1, extra 2) instead of the
// values of their time (version 0, extra 1), which turns versions and types into extras.
void RepairVideoAssetTypesV154(CDatabase& db, Dataset& ds, Dataset& ds2, int iVersion)
{
  constexpr int VideoAssetType_VERSION = 1;
  constexpr int VideoAssetType_EXTRA = 2;
  constexpr int VideoAssetTypeOwner_SYSTEM = 0;
  constexpr int VideoAssetTypeOwner_USER = 2;
  // The system types of extras since v152
  constexpr int VIDEO_EXTRA_ID_BEGIN = 40500;
  constexpr int VIDEO_EXTRA_ID_END = 40699;

  if (iVersion < 123)
  {
    // Step 123 created only the versions of the movies' files, using a system type
    ds.exec(db.PrepareSQL("UPDATE videoversion SET itemType = %i", VideoAssetType_VERSION));
    ds.exec(
        db.PrepareSQL("UPDATE videoversiontype SET itemType = %i WHERE id NOT BETWEEN %i AND %i",
                      VideoAssetType_VERSION, VIDEO_EXTRA_ID_BEGIN, VIDEO_EXTRA_ID_END));
  }
  else if (iVersion < 131 || iVersion >= 134)
  {
    // From v134 the damage may come from a previous upgrade, from an unknown version

    // The file of a movie is always a version
    ds.exec(db.PrepareSQL(
        "UPDATE videoversion SET itemType = %i "
        "WHERE media_type = 'movie' AND itemType = %i "
        "AND idFile = (SELECT m.idFile FROM movie m WHERE m.idMovie = videoversion.idMedia)",
        VideoAssetType_VERSION, VideoAssetType_EXTRA));

    // System types are version types, except the system types of extras
    ds.exec(db.PrepareSQL("UPDATE videoversiontype SET itemType = %i "
                          "WHERE owner = %i AND itemType = %i AND id NOT BETWEEN %i AND %i",
                          VideoAssetType_VERSION, VideoAssetTypeOwner_SYSTEM, VideoAssetType_EXTRA,
                          VIDEO_EXTRA_ID_BEGIN, VIDEO_EXTRA_ID_END));

    // Extras sharing a type with versions (a system type of versions, or a user-added extras type
    // also used by versions) get a user-added extras type of the same name
    ds.query(db.PrepareSQL("SELECT DISTINCT vvt.id, vvt.name "
                           "FROM videoversion vv "
                           "  JOIN videoversiontype vvt ON vvt.id = vv.idType "
                           "WHERE vv.itemType = %i AND "
                           "  ((vvt.owner = %i AND vvt.id NOT BETWEEN %i AND %i) OR "
                           "  (vvt.owner = %i AND vvt.itemType = %i AND vvt.id IN "
                           "    (SELECT idType FROM videoversion WHERE itemType = %i)))",
                           VideoAssetType_EXTRA, VideoAssetTypeOwner_SYSTEM, VIDEO_EXTRA_ID_BEGIN,
                           VIDEO_EXTRA_ID_END, VideoAssetTypeOwner_USER, VideoAssetType_EXTRA,
                           VideoAssetType_VERSION));
    while (!ds.eof())
    {
      const int idType{ds.fv(0).get_asInt()};
      ds2.exec(db.PrepareSQL(
          "INSERT INTO videoversiontype (id, name, owner, itemType) VALUES(NULL, '%s', %i, %i)",
          ds.fv(1).get_asString().c_str(), VideoAssetTypeOwner_USER, VideoAssetType_EXTRA));

      const int newId{static_cast<int>(ds2.lastinsertid())};
      ds2.exec(
          db.PrepareSQL("UPDATE videoversion SET idType = %i WHERE itemType = %i AND idType = %i",
                        newId, VideoAssetType_EXTRA, idType));
      ds.next();
    }
    ds.close();

    // User-added types used only by versions are version types
    ds.exec(db.PrepareSQL("UPDATE videoversiontype SET itemType = %i "
                          "WHERE owner = %i AND itemType = %i "
                          "AND id IN (SELECT idType FROM videoversion WHERE itemType = %i) "
                          "AND id NOT IN (SELECT idType FROM videoversion WHERE itemType = %i)",
                          VideoAssetType_VERSION, VideoAssetTypeOwner_USER, VideoAssetType_EXTRA,
                          VideoAssetType_VERSION, VideoAssetType_EXTRA));
  }
}

// A code with an ISO 639-1 equivalent becomes it, as BCP 47 prefers it. Any other is already the
// tag, or came from <languagecodes> or a language add-on and stays as it is, as in step 141.
void StoreStreamLanguagesAsTagsV157(CDatabase& db, Dataset& ds, Dataset& ds2)
{
  for (const char* column : {"strVideoLanguage", "strAudioLanguage", "strSubtitleLanguage"})
  {
    ds.query(db.PrepareSQL("SELECT DISTINCT %s FROM streamdetails WHERE %s <> ''", column, column));
    while (!ds.eof())
    {
      const std::string code{ds.fv(0).get_asString()};
      if (const auto alpha2 = KODI::LANGUAGE::I18N::Alpha2OfAlpha3B(code))
      {
        ds2.exec(db.PrepareSQL("UPDATE streamdetails SET %s = '%s' WHERE %s = '%s'", column,
                               std::string{*alpha2}.c_str(), column, code.c_str()));
      }
      ds.next();
    }
    ds.close();
  }
}
} // namespace KODI::DATABASE::MIGRATION

void CVideoDatabase::UpdateTables(int iVersion)
{
  // Important: DO NOT use CREATE TABLE [...] AS SELECT [...] - it does not work on MySQL with GTID consistency enforced

  if (iVersion < 76)
  {
    m_pDS->exec("ALTER TABLE settings ADD StereoMode integer");
    m_pDS->exec("ALTER TABLE settings ADD StereoInvert bool");
  }
  if (iVersion < 77)
    m_pDS->exec("ALTER TABLE streamdetails ADD strStereoMode text");

  if (iVersion < 81)
  { // add idParentPath to path table
    m_pDS->exec("ALTER TABLE path ADD idParentPath integer");
    std::map<std::string, int, std::less<>> paths;
    m_pDS->query("select idPath,strPath from path");
    while (!m_pDS->eof())
    {
      paths.try_emplace(m_pDS->fv(1).get_asString(), m_pDS->fv(0).get_asInt());
      m_pDS->next();
    }
    m_pDS->close();
    // run through these paths figuring out the parent path, and add to the table if found
    for (const auto& [path, pathId] : paths)
    {
      std::string parent = URIUtils::GetParentPath(path);
      auto j = paths.find(parent);
      if (j != paths.end())
        m_pDS->exec(
            PrepareSQL("UPDATE path SET idParentPath=%i WHERE idPath=%i", j->second, pathId));
    }
  }
  if (iVersion < 82)
  {
    // drop parent path id and basePath from tvshow table
    m_pDS->exec("UPDATE tvshow SET c16=NULL,c17=NULL");
  }
  if (iVersion < 83)
  {
    // drop duplicates in tvshow table, and update tvshowlinkpath accordingly

    class CShowItem
    {
    public:
      bool operator==(const CShowItem& r) const
      {
        return (!ident.empty() && ident == r.ident) || (title == r.title && year == r.year);
      };
      int id;
      int path;
      std::string title;
      std::string year;
      std::string ident;
    };

    constexpr int LOCAL_VIDEODB_ID_TV_TITLE = 0;
    constexpr int LOCAL_VIDEODB_ID_TV_PREMIERED = 5;
    constexpr int LOCAL_VIDEODB_ID_TV_IDENT_ID = 12;

    std::string sql = PrepareSQL(
        "SELECT tvshow.idShow,idPath,c%02d,c%02d,c%02d FROM tvshow JOIN tvshowlinkpath "
        "ON tvshow.idShow = tvshowlinkpath.idShow",
        LOCAL_VIDEODB_ID_TV_TITLE, LOCAL_VIDEODB_ID_TV_PREMIERED, LOCAL_VIDEODB_ID_TV_IDENT_ID);
    m_pDS->query(sql);
    std::vector<CShowItem> shows;
    while (!m_pDS->eof())
    {
      CShowItem& show = shows.emplace_back();
      show.id = m_pDS->fv(0).get_asInt();
      show.path = m_pDS->fv(1).get_asInt();
      show.title = m_pDS->fv(2).get_asString();
      show.year = m_pDS->fv(3).get_asString();
      show.ident = m_pDS->fv(4).get_asString();

      m_pDS->next();
    }
    m_pDS->close();
    if (!shows.empty())
    {
      for (auto i = shows.begin() + 1; i != shows.end(); ++i)
      {
        // has this show been found before?
        auto j = find(shows.begin(), i, *i);
        if (j != i)
        { // this is a duplicate
          // update the tvshowlinkpath table
          m_pDS->exec(
              PrepareSQL("UPDATE tvshowlinkpath SET idShow = %d WHERE idShow = %d AND idPath = %d",
                         j->id, i->id, i->path));
          // update episodes, seasons, movie links
          m_pDS->exec(PrepareSQL("UPDATE episode SET idShow = %d WHERE idShow = %d", j->id, i->id));
          m_pDS->exec(PrepareSQL("UPDATE seasons SET idShow = %d WHERE idShow = %d", j->id, i->id));
          m_pDS->exec(
              PrepareSQL("UPDATE movielinktvshow SET idShow = %d WHERE idShow = %d", j->id, i->id));
          // delete tvshow
          m_pDS->exec(PrepareSQL("DELETE FROM genrelinktvshow WHERE idShow=%i", i->id));
          m_pDS->exec(PrepareSQL("DELETE FROM actorlinktvshow WHERE idShow=%i", i->id));
          m_pDS->exec(PrepareSQL("DELETE FROM directorlinktvshow WHERE idShow=%i", i->id));
          m_pDS->exec(PrepareSQL("DELETE FROM studiolinktvshow WHERE idShow=%i", i->id));
          m_pDS->exec(PrepareSQL("DELETE FROM tvshow WHERE idShow = %d", i->id));
        }
      }
      // cleanup duplicate seasons
      m_pDS->exec("DELETE FROM seasons WHERE idSeason NOT IN (SELECT idSeason FROM (SELECT "
                  "min(idSeason) as idSeason FROM seasons GROUP BY idShow,season) AS sub)");
    }
  }
  if (iVersion < 84)
  {
    // replace any multipaths in tvshowlinkpath table

    class CShowLink
    {
    public:
      int show;
      int pathId;
      std::string path;
    };

    m_pDS->query("SELECT idShow, tvshowlinkpath.idPath, strPath FROM tvshowlinkpath JOIN path ON "
                 "tvshowlinkpath.idPath=path.idPath WHERE path.strPath LIKE 'multipath://%'");
    std::vector<CShowLink> shows;
    while (!m_pDS->eof())
    {
      CShowLink& link = shows.emplace_back();
      link.show = m_pDS->fv(0).get_asInt();
      link.pathId = m_pDS->fv(1).get_asInt();
      link.path = m_pDS->fv(2).get_asString();

      m_pDS->next();
    }
    m_pDS->close();
    // update these
    for (const auto& show : shows)
    {
      std::vector<std::string> paths;
      CMultiPathDirectory::GetPaths(show.path, paths);
      for (const auto& path : paths)
      {
        const int idPath = AddPath(path, URIUtils::GetParentPath(path));
        /* we can't rely on REPLACE INTO here as analytics (indices) aren't online yet */
        if (GetSingleValue(PrepareSQL("SELECT 1 FROM tvshowlinkpath WHERE idShow=%i AND idPath=%i",
                                      show.show, idPath))
                .empty())
          m_pDS->exec(PrepareSQL("INSERT INTO tvshowlinkpath(idShow, idPath) VALUES(%i,%i)",
                                 show.show, idPath));
      }
      m_pDS->exec(PrepareSQL("DELETE FROM tvshowlinkpath WHERE idShow=%i AND idPath=%i", show.show,
                             show.pathId));
    }
  }
  if (iVersion < 85)
  {
    // drop multipaths from the path table - they're not needed for anything at all
    m_pDS->exec("DELETE FROM path WHERE strPath LIKE 'multipath://%'");
  }
  if (iVersion < 87)
  { // due to the tvshow merging above, there could be orphaned season or show art
    m_pDS->exec("DELETE from art WHERE media_type='tvshow' AND NOT EXISTS (SELECT 1 FROM tvshow "
                "WHERE tvshow.idShow = art.media_id)");
    m_pDS->exec("DELETE from art WHERE media_type='season' AND NOT EXISTS (SELECT 1 FROM seasons "
                "WHERE seasons.idSeason = art.media_id)");
  }
  if (iVersion < 91)
  {
    // create actor link table
    m_pDS->exec("CREATE TABLE actor_link(actor_id INT, media_id INT, media_type TEXT, role TEXT, "
                "cast_order INT)");
    m_pDS->exec("INSERT INTO actor_link(actor_id, media_id, media_type, role, cast_order) SELECT "
                "DISTINCT idActor, idMovie, 'movie', strRole, iOrder from actorlinkmovie");
    m_pDS->exec("INSERT INTO actor_link(actor_id, media_id, media_type, role, cast_order) SELECT "
                "DISTINCT idActor, idShow, 'tvshow', strRole, iOrder from actorlinktvshow");
    m_pDS->exec("INSERT INTO actor_link(actor_id, media_id, media_type, role, cast_order) SELECT "
                "DISTINCT idActor, idEpisode, 'episode', strRole, iOrder from actorlinkepisode");
    m_pDS->exec("DROP TABLE IF EXISTS actorlinkmovie");
    m_pDS->exec("DROP TABLE IF EXISTS actorlinktvshow");
    m_pDS->exec("DROP TABLE IF EXISTS actorlinkepisode");
    m_pDS->exec("CREATE TABLE actor(actor_id INTEGER PRIMARY KEY, name TEXT, art_urls TEXT)");
    m_pDS->exec(
        "INSERT INTO actor(actor_id, name, art_urls) SELECT idActor,strActor,strThumb FROM actors");
    m_pDS->exec("DROP TABLE IF EXISTS actors");

    // directors
    m_pDS->exec("CREATE TABLE director_link(actor_id INTEGER, media_id INTEGER, media_type TEXT)");
    m_pDS->exec("INSERT INTO director_link(actor_id, media_id, media_type) SELECT DISTINCT "
                "idDirector, idMovie, 'movie' FROM directorlinkmovie");
    m_pDS->exec("INSERT INTO director_link(actor_id, media_id, media_type) SELECT DISTINCT "
                "idDirector, idShow, 'tvshow' FROM directorlinktvshow");
    m_pDS->exec("INSERT INTO director_link(actor_id, media_id, media_type) SELECT DISTINCT "
                "idDirector, idEpisode, 'episode' FROM directorlinkepisode");
    m_pDS->exec("INSERT INTO director_link(actor_id, media_id, media_type) SELECT DISTINCT "
                "idDirector, idMVideo, 'musicvideo' FROM directorlinkmusicvideo");
    m_pDS->exec("DROP TABLE IF EXISTS directorlinkmovie");
    m_pDS->exec("DROP TABLE IF EXISTS directorlinktvshow");
    m_pDS->exec("DROP TABLE IF EXISTS directorlinkepisode");
    m_pDS->exec("DROP TABLE IF EXISTS directorlinkmusicvideo");

    // writers
    m_pDS->exec("CREATE TABLE writer_link(actor_id INTEGER, media_id INTEGER, media_type TEXT)");
    m_pDS->exec("INSERT INTO writer_link(actor_id, media_id, media_type) SELECT DISTINCT idWriter, "
                "idMovie, 'movie' FROM writerlinkmovie");
    m_pDS->exec("INSERT INTO writer_link(actor_id, media_id, media_type) SELECT DISTINCT idWriter, "
                "idEpisode, 'episode' FROM writerlinkepisode");
    m_pDS->exec("DROP TABLE IF EXISTS writerlinkmovie");
    m_pDS->exec("DROP TABLE IF EXISTS writerlinkepisode");

    // music artist
    m_pDS->exec("INSERT INTO actor_link(actor_id, media_id, media_type) SELECT DISTINCT idArtist, "
                "idMVideo, 'musicvideo' FROM artistlinkmusicvideo");
    m_pDS->exec("DROP TABLE IF EXISTS artistlinkmusicvideo");

    // studios
    m_pDS->exec("CREATE TABLE studio_link(studio_id INTEGER, media_id INTEGER, media_type TEXT)");
    m_pDS->exec("INSERT INTO studio_link(studio_id, media_id, media_type) SELECT DISTINCT "
                "idStudio, idMovie, 'movie' FROM studiolinkmovie");
    m_pDS->exec("INSERT INTO studio_link(studio_id, media_id, media_type) SELECT DISTINCT "
                "idStudio, idShow, 'tvshow' FROM studiolinktvshow");
    m_pDS->exec("INSERT INTO studio_link(studio_id, media_id, media_type) SELECT DISTINCT "
                "idStudio, idMVideo, 'musicvideo' FROM studiolinkmusicvideo");
    m_pDS->exec("DROP TABLE IF EXISTS studiolinkmovie");
    m_pDS->exec("DROP TABLE IF EXISTS studiolinktvshow");
    m_pDS->exec("DROP TABLE IF EXISTS studiolinkmusicvideo");
    m_pDS->exec("CREATE TABLE studionew(studio_id INTEGER PRIMARY KEY, name TEXT)");
    m_pDS->exec("INSERT INTO studionew(studio_id, name) SELECT idStudio,strStudio FROM studio");
    m_pDS->exec("DROP TABLE IF EXISTS studio");
    m_pDS->exec("ALTER TABLE studionew RENAME TO studio");

    // genres
    m_pDS->exec("CREATE TABLE genre_link(genre_id INTEGER, media_id INTEGER, media_type TEXT)");
    m_pDS->exec("INSERT INTO genre_link(genre_id, media_id, media_type) SELECT DISTINCT idGenre, "
                "idMovie, 'movie' FROM genrelinkmovie");
    m_pDS->exec("INSERT INTO genre_link(genre_id, media_id, media_type) SELECT DISTINCT idGenre, "
                "idShow, 'tvshow' FROM genrelinktvshow");
    m_pDS->exec("INSERT INTO genre_link(genre_id, media_id, media_type) SELECT DISTINCT idGenre, "
                "idMVideo, 'musicvideo' FROM genrelinkmusicvideo");
    m_pDS->exec("DROP TABLE IF EXISTS genrelinkmovie");
    m_pDS->exec("DROP TABLE IF EXISTS genrelinktvshow");
    m_pDS->exec("DROP TABLE IF EXISTS genrelinkmusicvideo");
    m_pDS->exec("CREATE TABLE genrenew(genre_id INTEGER PRIMARY KEY, name TEXT)");
    m_pDS->exec("INSERT INTO genrenew(genre_id, name) SELECT idGenre,strGenre FROM genre");
    m_pDS->exec("DROP TABLE IF EXISTS genre");
    m_pDS->exec("ALTER TABLE genrenew RENAME TO genre");

    // country
    m_pDS->exec("CREATE TABLE country_link(country_id INTEGER, media_id INTEGER, media_type TEXT)");
    m_pDS->exec("INSERT INTO country_link(country_id, media_id, media_type) SELECT DISTINCT "
                "idCountry, idMovie, 'movie' FROM countrylinkmovie");
    m_pDS->exec("DROP TABLE IF EXISTS countrylinkmovie");
    m_pDS->exec("CREATE TABLE countrynew(country_id INTEGER PRIMARY KEY, name TEXT)");
    m_pDS->exec(
        "INSERT INTO countrynew(country_id, name) SELECT idCountry,strCountry FROM country");
    m_pDS->exec("DROP TABLE IF EXISTS country");
    m_pDS->exec("ALTER TABLE countrynew RENAME TO country");

    // tags
    m_pDS->exec("CREATE TABLE tag_link(tag_id INTEGER, media_id INTEGER, media_type TEXT)");
    m_pDS->exec("INSERT INTO tag_link(tag_id, media_id, media_type) SELECT DISTINCT idTag, "
                "idMedia, media_type FROM taglinks");
    m_pDS->exec("DROP TABLE IF EXISTS taglinks");
    m_pDS->exec("CREATE TABLE tagnew(tag_id INTEGER PRIMARY KEY, name TEXT)");
    m_pDS->exec("INSERT INTO tagnew(tag_id, name) SELECT idTag,strTag FROM tag");
    m_pDS->exec("DROP TABLE IF EXISTS tag");
    m_pDS->exec("ALTER TABLE tagnew RENAME TO tag");
  }

  if (iVersion < 93)
  {
    // cleanup main tables
    constexpr int LOCAL_VIDEODB_MAX_COLUMNS = 24;

    std::string valuesSql;
    for (int i = 0; i < LOCAL_VIDEODB_MAX_COLUMNS; i++)
    {
      valuesSql += StringUtils::Format("c{:02} = TRIM(c{:02})", i, i);
      if (i < LOCAL_VIDEODB_MAX_COLUMNS - 1)
        valuesSql += ",";
    }
    m_pDS->exec("UPDATE episode SET " + valuesSql);
    m_pDS->exec("UPDATE movie SET " + valuesSql);
    m_pDS->exec("UPDATE musicvideo SET " + valuesSql);
    m_pDS->exec("UPDATE tvshow SET " + valuesSql);

    // cleanup additional tables
    static const std::map<std::string, std::vector<std::string>, std::less<>> additionalTablesMap =
        {{"actor", {"actor_link", "director_link", "writer_link"}},
         {"studio", {"studio_link"}},
         {"genre", {"genre_link"}},
         {"country", {"country_link"}},
         {"tag", {"tag_link"}}};
    for (const auto& [table, links] : additionalTablesMap)
    {
      std::string tablePk = table + "_id";
      std::map<int, std::string> duplicatesMinMap;
      std::map<int, std::string> duplicatesMap;

      // cleanup name
      m_pDS->exec(PrepareSQL("UPDATE %s SET name = TRIM(name)", table.c_str()));

      // shrink name to length 255
      m_pDS->exec(PrepareSQL("UPDATE %s SET name = SUBSTR(name, 1, 255) WHERE LENGTH(name) > 255",
                             table.c_str()));

      // fetch main entries
      m_pDS->query(PrepareSQL("SELECT MIN(%s), name FROM %s GROUP BY name HAVING COUNT(1) > 1",
                              tablePk.c_str(), table.c_str()));

      while (!m_pDS->eof())
      {
        duplicatesMinMap.try_emplace(m_pDS->fv(0).get_asInt(), m_pDS->fv(1).get_asString());
        m_pDS->next();
      }
      m_pDS->close();

      // fetch duplicate entries
      for (const auto& [min, name] : duplicatesMinMap)
      {
        m_pDS->query(PrepareSQL("SELECT %s FROM %s WHERE name = '%s' AND %s <> %i", tablePk.c_str(),
                                table.c_str(), name.c_str(), tablePk.c_str(), min));

        std::stringstream ids;
        while (!m_pDS->eof())
        {
          int id = m_pDS->fv(0).get_asInt();
          m_pDS->next();

          ids << id;
          if (!m_pDS->eof())
            ids << ",";
        }
        m_pDS->close();

        duplicatesMap.try_emplace(min, ids.str());
      }

      // cleanup duplicates in link tables
      for (const auto& subTable : links)
      {
        // create indexes to speed up things
        m_pDS->exec(PrepareSQL("CREATE INDEX ix_%s ON %s (%s)", subTable.c_str(), subTable.c_str(),
                               tablePk.c_str()));

        // migrate every duplicate entry to the main entry
        for (const auto& [min, name] : duplicatesMap)
        {
          m_pDS->exec(PrepareSQL("UPDATE %s SET %s = %i WHERE %s IN (%s) ", subTable.c_str(),
                                 tablePk.c_str(), min, tablePk.c_str(), name.c_str()));
        }

        // clear all duplicates in the link tables
        if (subTable == "actor_link")
        {
          // as a distinct won't work because of role and cast_order and a group by kills a
          // low powered mysql, we de-dupe it with REPLACE INTO while using the real unique index
          m_pDS->exec("CREATE TABLE temp_actor_link(actor_id INT, media_id INT, media_type TEXT, "
                      "role TEXT, cast_order INT)");
          m_pDS->exec("CREATE UNIQUE INDEX ix_temp_actor_link ON temp_actor_link (actor_id, "
                      "media_type(20), media_id)");
          m_pDS->exec("REPLACE INTO temp_actor_link SELECT * FROM actor_link");
          m_pDS->exec("DROP INDEX ix_temp_actor_link ON temp_actor_link");
        }
        else
        {
          m_pDS->exec(PrepareSQL("CREATE TABLE temp_%s AS SELECT DISTINCT * FROM %s",
                                 subTable.c_str(), subTable.c_str()));
        }

        m_pDS->exec(PrepareSQL("DROP TABLE IF EXISTS %s", subTable.c_str()));

        m_pDS->exec(
            PrepareSQL("ALTER TABLE temp_%s RENAME TO %s", subTable.c_str(), subTable.c_str()));
      }

      // delete duplicates in main table
      for (const auto& [_, name] : duplicatesMap)
      {
        m_pDS->exec(PrepareSQL("DELETE FROM %s WHERE %s IN (%s)", table.c_str(), tablePk.c_str(),
                               name.c_str()));
      }
    }
  }

  if (iVersion < 96)
  {
    m_pDS->exec("ALTER TABLE movie ADD userrating integer");
    m_pDS->exec("ALTER TABLE episode ADD userrating integer");
    m_pDS->exec("ALTER TABLE tvshow ADD userrating integer");
    m_pDS->exec("ALTER TABLE musicvideo ADD userrating integer");
  }

  if (iVersion < 97)
    m_pDS->exec("ALTER TABLE `sets` ADD strOverview TEXT");

  if (iVersion < 98)
    m_pDS->exec("ALTER TABLE seasons ADD name text");

  if (iVersion < 99)
  {
    constexpr int LOCAL_VIDEODB_ID_EPISODE_SEASON = 12;

    // Add idSeason to episode table, so we don't have to join via idShow and season in the future
    m_pDS->exec("ALTER TABLE episode ADD idSeason integer");

    m_pDS->query("SELECT idSeason, idShow, season FROM seasons");
    while (!m_pDS->eof())
    {
      m_pDS2->exec(PrepareSQL("UPDATE episode "
                              "SET idSeason = %d "
                              "WHERE "
                              "episode.idShow = %d AND "
                              "episode.c%02d = %d",
                              m_pDS->fv(0).get_asInt(), m_pDS->fv(1).get_asInt(),
                              LOCAL_VIDEODB_ID_EPISODE_SEASON, m_pDS->fv(2).get_asInt()));

      m_pDS->next();
    }
    m_pDS->close();
  }
  if (iVersion < 101)
    m_pDS->exec("ALTER TABLE seasons ADD userrating INTEGER");

  if (iVersion < 102)
  {
    constexpr int LOCAL_VIDEODB_ID_EPISODE_VOTES = 2;
    constexpr int LOCAL_VIDEODB_ID_EPISODE_RATING_ID = 3;
    constexpr int LOCAL_VIDEODB_ID_VOTES = 4;
    constexpr int LOCAL_VIDEODB_ID_RATING_ID = 5;
    constexpr int LOCAL_VIDEODB_ID_TV_VOTES = 3;
    constexpr int LOCAL_VIDEODB_ID_TV_RATING_ID = 4;

    m_pDS->exec("CREATE TABLE rating (rating_id INTEGER PRIMARY KEY, media_id INTEGER, media_type "
                "TEXT, rating_type TEXT, rating FLOAT, votes INTEGER)");

    std::string sql = PrepareSQL("SELECT DISTINCT idMovie, c%02d, c%02d FROM movie",
                                 LOCAL_VIDEODB_ID_RATING_ID, LOCAL_VIDEODB_ID_VOTES);
    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      m_pDS2->exec(PrepareSQL("INSERT INTO rating(media_id, media_type, rating_type, rating, "
                              "votes) VALUES (%i, 'movie', 'default', %f, %i)",
                              m_pDS->fv(0).get_asInt(),
                              std::strtod(m_pDS->fv(1).get_asString().c_str(), nullptr),
                              StringUtils::ReturnDigits(m_pDS->fv(2).get_asString())));
      const auto idRating = static_cast<int>(m_pDS2->lastinsertid());
      m_pDS2->exec(PrepareSQL("UPDATE movie SET c%02d=%i WHERE idMovie=%i",
                              LOCAL_VIDEODB_ID_RATING_ID, idRating, m_pDS->fv(0).get_asInt()));
      m_pDS->next();
    }
    m_pDS->close();

    sql = PrepareSQL("SELECT DISTINCT idShow, c%02d, c%02d FROM tvshow",
                     LOCAL_VIDEODB_ID_TV_RATING_ID, LOCAL_VIDEODB_ID_TV_VOTES);
    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      m_pDS2->exec(PrepareSQL("INSERT INTO rating(media_id, media_type, rating_type, rating, "
                              "votes) VALUES (%i, 'tvshow', 'default', %f, %i)",
                              m_pDS->fv(0).get_asInt(),
                              std::strtod(m_pDS->fv(1).get_asString().c_str(), nullptr),
                              StringUtils::ReturnDigits(m_pDS->fv(2).get_asString())));
      const auto idRating = static_cast<int>(m_pDS2->lastinsertid());
      m_pDS2->exec(PrepareSQL("UPDATE tvshow SET c%02d=%i WHERE idShow=%i",
                              LOCAL_VIDEODB_ID_TV_RATING_ID, idRating, m_pDS->fv(0).get_asInt()));
      m_pDS->next();
    }
    m_pDS->close();

    sql = PrepareSQL("SELECT DISTINCT idEpisode, c%02d, c%02d FROM episode",
                     LOCAL_VIDEODB_ID_EPISODE_RATING_ID, LOCAL_VIDEODB_ID_EPISODE_VOTES);
    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      m_pDS2->exec(PrepareSQL("INSERT INTO rating(media_id, media_type, rating_type, rating, "
                              "votes) VALUES (%i, 'episode', 'default', %f, %i)",
                              m_pDS->fv(0).get_asInt(),
                              std::strtod(m_pDS->fv(1).get_asString().c_str(), nullptr),
                              StringUtils::ReturnDigits(m_pDS->fv(2).get_asString())));
      const auto idRating = static_cast<int>(m_pDS2->lastinsertid());
      m_pDS2->exec(PrepareSQL("UPDATE episode SET c%02d=%i WHERE idEpisode=%i",
                              LOCAL_VIDEODB_ID_EPISODE_RATING_ID, idRating,
                              m_pDS->fv(0).get_asInt()));
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 103)
  {
    m_pDS->exec("ALTER TABLE settings ADD VideoStream integer");
    m_pDS->exec("ALTER TABLE streamdetails ADD strVideoLanguage text");
  }

  if (iVersion < 104)
  {
    constexpr int LOCAL_VIDEODB_ID_EPISODE_RUNTIME = 9;

    m_pDS->exec("ALTER TABLE tvshow ADD duration INTEGER");

    std::string sql =
        PrepareSQL("SELECT episode.idShow, MAX(episode.c%02d) "
                   "FROM episode "

                   "LEFT JOIN streamdetails "
                   "ON streamdetails.idFile = episode.idFile "
                   "AND streamdetails.iStreamType = 0 " // only grab video streams

                   "WHERE episode.c%02d <> streamdetails.iVideoDuration "
                   "OR streamdetails.iVideoDuration IS NULL "
                   "GROUP BY episode.idShow",
                   LOCAL_VIDEODB_ID_EPISODE_RUNTIME, LOCAL_VIDEODB_ID_EPISODE_RUNTIME);

    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      m_pDS2->exec(PrepareSQL("UPDATE tvshow SET duration=%i WHERE idShow=%i",
                              m_pDS->fv(1).get_asInt(), m_pDS->fv(0).get_asInt()));
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 105)
  {
    constexpr int LOCAL_VIDEODB_ID_YEAR = 7;
    constexpr int LOCAL_VIDEODB_ID_MUSICVIDEO_YEAR = 7;

    m_pDS->exec("ALTER TABLE movie ADD premiered TEXT");
    m_pDS->exec(PrepareSQL("UPDATE movie SET premiered=c%02d", LOCAL_VIDEODB_ID_YEAR));
    m_pDS->exec("ALTER TABLE musicvideo ADD premiered TEXT");
    m_pDS->exec(
        PrepareSQL("UPDATE musicvideo SET premiered=c%02d", LOCAL_VIDEODB_ID_MUSICVIDEO_YEAR));
  }

  if (iVersion < 107)
  {
    constexpr int LOCAL_VIDEODB_ID_IDENT_ID = 9;
    constexpr int LOCAL_VIDEODB_ID_TV_IDENT_ID = 12;
    constexpr int LOCAL_VIDEODB_ID_EPISODE_IDENT_ID = 20;

    // need this due to the nested GetScraperPath query
    std::unique_ptr<Dataset> pDS;
    pDS.reset(m_pDB->CreateDataset());
    if (nullptr == pDS)
      return;

    pDS->exec("CREATE TABLE uniqueid (uniqueid_id INTEGER PRIMARY KEY, media_id INTEGER, "
              "media_type TEXT, value TEXT, type TEXT)");

    for (int i = 0; i < 3; ++i)
    {
      std::string mediatype;
      std::string columnID;
      int columnUniqueID;
      switch (i)
      {
        case 0:
          mediatype = "movie";
          columnID = "idMovie";
          columnUniqueID = LOCAL_VIDEODB_ID_IDENT_ID;
          break;
        case 1:
          mediatype = "tvshow";
          columnID = "idShow";
          columnUniqueID = LOCAL_VIDEODB_ID_TV_IDENT_ID;
          break;
        case 2:
          mediatype = "episode";
          columnID = "idEpisode";
          columnUniqueID = LOCAL_VIDEODB_ID_EPISODE_IDENT_ID;
          break;
        default:
          continue;
      }
      pDS->query(PrepareSQL("SELECT %s, c%02d FROM %s", columnID.c_str(), columnUniqueID,
                            mediatype.c_str()));
      while (!pDS->eof())
      {
        std::string uniqueid = pDS->fv(1).get_asString();
        if (!uniqueid.empty())
        {
          int mediaid = pDS->fv(0).get_asInt();
          if (StringUtils::StartsWith(uniqueid, "tt"))
            m_pDS2->exec(PrepareSQL("INSERT INTO uniqueid(media_id, media_type, type, value) "
                                    "VALUES (%i, '%s', 'imdb', '%s')",
                                    mediaid, mediatype.c_str(), uniqueid.c_str()));
          else
            m_pDS2->exec(PrepareSQL("INSERT INTO uniqueid(media_id, media_type, type, value) "
                                    "VALUES (%i, '%s', 'unknown', '%s')",
                                    mediaid, mediatype.c_str(), uniqueid.c_str()));
          m_pDS2->exec(PrepareSQL("UPDATE %s SET c%02d='%i' WHERE %s=%i", mediatype.c_str(),
                                  columnUniqueID, static_cast<int>(m_pDS2->lastinsertid()),
                                  columnID.c_str(), mediaid));
        }
        pDS->next();
      }
      pDS->close();
    }
  }

  if (iVersion < 109)
  {
    m_pDS->exec("ALTER TABLE settings RENAME TO settingsold");
    m_pDS->exec(
        "CREATE TABLE settings ( idFile integer, Deinterlace bool,"
        "ViewMode integer,ZoomAmount float, PixelRatio float, VerticalShift float, AudioStream "
        "integer, SubtitleStream integer,"
        "SubtitleDelay float, SubtitlesOn bool, Brightness float, Contrast float, Gamma float,"
        "VolumeAmplification float, AudioDelay float, ResumeTime integer,"
        "Sharpness float, NoiseReduction float, NonLinStretch bool, PostProcess bool,"
        "ScalingMethod integer, DeinterlaceMode integer, StereoMode integer, StereoInvert bool, "
        "VideoStream integer)");
    m_pDS->exec("INSERT INTO settings SELECT idFile, Deinterlace, ViewMode, ZoomAmount, "
                "PixelRatio, VerticalShift, AudioStream, SubtitleStream, SubtitleDelay, "
                "SubtitlesOn, Brightness, Contrast, Gamma, VolumeAmplification, AudioDelay, "
                "ResumeTime, Sharpness, NoiseReduction, NonLinStretch, PostProcess, ScalingMethod, "
                "DeinterlaceMode, StereoMode, StereoInvert, VideoStream FROM settingsold");
    m_pDS->exec("DROP TABLE settingsold");
  }

  if (iVersion < 110)
  {
    m_pDS->exec("ALTER TABLE settings ADD TonemapMethod integer");
    m_pDS->exec("ALTER TABLE settings ADD TonemapParam float");
  }

  if (iVersion < 111)
    m_pDS->exec("ALTER TABLE settings ADD Orientation integer");

  if (iVersion < 112)
    m_pDS->exec("ALTER TABLE settings ADD CenterMixLevel integer");

  if (iVersion < 113)
  {
    // fb9c25f5 and e5f6d204 changed the behavior of path splitting for plugin URIs (previously it would only use the root)
    // Re-split paths for plugin files in order to maintain watched state etc.
    m_pDS->query("SELECT files.idFile, files.strFilename, path.strPath FROM files LEFT JOIN path "
                 "ON files.idPath = path.idPath WHERE files.strFilename LIKE 'plugin://%'");
    while (!m_pDS->eof())
    {
      std::string path;
      std::string fn;
      SplitPath(m_pDS->fv(1).get_asString(), path, fn);
      if (path != m_pDS->fv(2).get_asString())
      {
        int pathid = -1;
        m_pDS2->query(PrepareSQL("SELECT idPath FROM path WHERE strPath='%s'", path.c_str()));
        if (!m_pDS2->eof())
          pathid = m_pDS2->fv(0).get_asInt();
        m_pDS2->close();
        if (pathid < 0)
        {
          std::string parent = URIUtils::GetParentPath(path);
          int parentid = -1;
          m_pDS2->query(PrepareSQL("SELECT idPath FROM path WHERE strPath='%s'", parent.c_str()));
          if (!m_pDS2->eof())
            parentid = m_pDS2->fv(0).get_asInt();
          m_pDS2->close();
          if (parentid < 0)
          {
            m_pDS2->exec(PrepareSQL("INSERT INTO path (strPath) VALUES ('%s')", parent.c_str()));
            parentid = static_cast<int>(m_pDS2->lastinsertid());
          }
          m_pDS2->exec(PrepareSQL("INSERT INTO path (strPath, idParentPath) VALUES ('%s', %i)",
                                  path.c_str(), parentid));
          pathid = static_cast<int>(m_pDS2->lastinsertid());
        }
        m_pDS2->query(PrepareSQL("SELECT idFile FROM files WHERE strFileName='%s' AND idPath=%i",
                                 fn.c_str(), pathid));
        bool exists = !m_pDS2->eof();
        m_pDS2->close();
        if (exists)
          m_pDS2->exec(PrepareSQL("DELETE FROM files WHERE idFile=%i", m_pDS->fv(0).get_asInt()));
        else
          m_pDS2->exec(PrepareSQL("UPDATE files SET idPath=%i WHERE idFile=%i", pathid,
                                  m_pDS->fv(0).get_asInt()));
      }
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 119)
    m_pDS->exec("ALTER TABLE path ADD allAudio bool");

  if (iVersion < 120)
    m_pDS->exec("ALTER TABLE streamdetails ADD strHdrType text");

  if (iVersion < 121)
  {
    // https://github.com/xbmc/xbmc/issues/21253 - Kodi picks up wrong "year" for PVR recording.

    m_pDS->query("SELECT idFile, strFilename FROM files WHERE strFilename LIKE '% (1969)%.pvr' OR "
                 "strFilename LIKE '% (1601)%.pvr'");
    while (!m_pDS->eof())
    {
      std::string fixedFileName = m_pDS->fv(1).get_asString();
      size_t pos = fixedFileName.find(" (1969)");
      if (pos == std::string::npos)
        pos = fixedFileName.find(" (1601)");

      if (pos != std::string::npos)
      {
        fixedFileName.erase(pos, 7);

        m_pDS2->exec(PrepareSQL("UPDATE files SET strFilename='%s' WHERE idFile=%i",
                                fixedFileName.c_str(), m_pDS->fv(0).get_asInt()));
      }
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 123)
  {
    constexpr int VideoAssetType_VERSION = 1;
    constexpr int VIDEO_VERSION_ID_DEFAULT = 40400;

    // create videoversiontype table
    m_pDS->exec("CREATE TABLE videoversiontype (id INTEGER PRIMARY KEY, name TEXT, owner INTEGER)");
    KODI::DATABASE::MIGRATION::InitializeVideoVersionTypeTableV123(*this);

    // create videoversion table
    m_pDS->exec("CREATE TABLE videoversion (idFile INTEGER PRIMARY KEY, idMedia INTEGER, mediaType "
                "TEXT, itemType INTEGER, idType INTEGER)");
    m_pDS->exec(PrepareSQL(
        "INSERT INTO videoversion SELECT idFile, idMovie, 'movie', '%i', '%i' FROM movie",
        VideoAssetType_VERSION, VIDEO_VERSION_ID_DEFAULT));
  }

  if (iVersion < 127)
  {
    constexpr int VideoAssetType_VERSION = 1;
    constexpr int VideoAssetType_EXTRA = 2;
    constexpr int VideoAssetTypeOwner_USER = 2;
    constexpr int VIDEO_VERSION_ID_END = 40800;

    m_pDS->exec("ALTER TABLE videoversiontype ADD itemType INTEGER");

    // First, assume all types are video version types
    m_pDS->exec(PrepareSQL("UPDATE videoversiontype SET itemType = %i", VideoAssetType_VERSION));

    // Then, check current extras entries and their assigned item type and migrate it

    // get all assets with extras item type
    m_pDS->query("SELECT DISTINCT idType FROM videoversion WHERE itemType = 1");
    while (!m_pDS->eof())
    {
      const int idType{m_pDS->fv(0).get_asInt()};
      if (idType > VIDEO_VERSION_ID_END)
      {
        // user-added type for extras. change its item type to extras
        m_pDS2->exec(PrepareSQL("UPDATE videoversiontype SET itemType = %i WHERE id = %i",
                                VideoAssetType_EXTRA, idType));
      }
      else
      {
        // system type used for an extra. copy as extras item type.
        m_pDS2->query(
            PrepareSQL("SELECT itemType, name FROM videoversiontype WHERE id = %i", idType));
        if (m_pDS2->fv(0).get_asInt() == 0)
        {
          // currently a versions type, create a corresponding user-added type for extras
          m_pDS2->exec(PrepareSQL(
              "INSERT INTO videoversiontype (id, name, owner, itemType) VALUES(NULL, '%s', %i, %i)",
              m_pDS2->fv(1).get_asString().c_str(), VideoAssetTypeOwner_USER,
              VideoAssetType_EXTRA));

          // update the respective extras to use the new extras type
          const int newId{static_cast<int>(m_pDS2->lastinsertid())};
          m_pDS2->exec(
              PrepareSQL("UPDATE videoversion SET idType = %i WHERE itemType = 1 AND idType = %i",
                         newId, idType));
        }
        m_pDS2->close();
      }
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 128)
  {
    constexpr int VideoAssetType_VERSION = 1;
    constexpr int VideoAssetTypeOwner_USER = 2;

    m_pDS->exec("CREATE TABLE videoversion_new "
                "(idFile INTEGER PRIMARY KEY, idMedia INTEGER, media_type TEXT, "
                " itemType INTEGER, idType INTEGER)");
    m_pDS->exec("INSERT INTO videoversion_new "
                " (idFile, idMedia, media_type, itemType, idType) "
                "SELECT idFile, idMedia, mediaType, itemType, idType FROM videoversion");
    m_pDS->exec("DROP TABLE videoversion");
    m_pDS->exec("ALTER TABLE videoversion_new RENAME TO videoversion");

    // Fix gap in the migration to videodb v127 for unused user-defined video version types.
    // Unfortunately due to original design we cannot tell which ones were movie versions or
    // extras and now they're all displayed in the version type selection for movies.
    // Remove them all as the better fix of providing a GUI to manage version types will not be
    // available in Omega v21. That implies the loss of the unused user-defined version names
    // created since v21 beta 2.
    m_pDS2->exec(PrepareSQL("DELETE FROM videoversiontype "
                            "WHERE id NOT IN (SELECT idType FROM videoversion) "
                            "AND owner = %i "
                            "AND itemType = %i",
                            VideoAssetTypeOwner_USER, VideoAssetType_VERSION));
  }

  if (iVersion < 131)
  {
    constexpr int VideoAssetType_VERSION = 1;
    constexpr int VideoAssetTypeOwner_USER = 2;

    // Remove quality-like predefined version types

    // Retrieve current utilization per type
    m_pDS->query("SELECT vvt.id, vvt.name, count(vv.idType) "
                 "FROM videoversiontype vvt "
                 "  LEFT JOIN videoversion vv ON vvt.id = vv.idType "
                 "WHERE vvt.id = 40405 OR vvt.id BETWEEN 40418 AND 40430 "
                 "GROUP BY vvt.id");

    while (!m_pDS->eof())
    {
      const int typeId{m_pDS->fv(0).get_asInt()};
      const std::string typeName{m_pDS->fv(1).get_asString()};
      const int versionsCount{m_pDS->fv(2).get_asInt()};

      if (versionsCount > 0)
      {
        // type used by some versions, recreate as user type and link the versions to the new id
        m_pDS2->exec(PrepareSQL(
            "INSERT INTO videoversiontype (id, name, owner, itemType) VALUES(NULL, '%s', %i, %i)",
            typeName.c_str(), VideoAssetTypeOwner_USER, VideoAssetType_VERSION));

        const int newId{static_cast<int>(m_pDS2->lastinsertid())};

        m_pDS2->exec(
            PrepareSQL("UPDATE videoversion SET idType = %i WHERE idType = %i", newId, typeId));
      }
      m_pDS2->exec(PrepareSQL("DELETE FROM videoversiontype WHERE id = %i", typeId));
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 133)
  {
    // Remove episodes with invalid idSeason values.
    // Since 2015 they were masked from episode_view and are not going to be missed.
    // Those records would be misses in database converted in 2015 (see videodb version 99).

    m_pDS->exec("DELETE FROM episode WHERE idSeason NOT IN (SELECT idSeason from seasons)");
  }

  if (iVersion < 134)
  {
    // renumber itemType to free the value 0 for nodes navigation
    // former value 0 for versions becomes 1
    // former value 1 for extras becomes 2

    constexpr int VIDEOASSETTYPE_VERSION_OLD{0};
    constexpr int VIDEOASSETTYPE_EXTRA_OLD{1};

    m_pDS->query(
        PrepareSQL("SELECT itemType FROM videoversion WHERE itemType NOT IN (%i, %i) UNION ALL "
                   "SELECT itemType FROM videoversiontype WHERE itemType NOT IN (%i, %i) "
                   "LIMIT 1 ",
                   VIDEOASSETTYPE_VERSION_OLD, VIDEOASSETTYPE_EXTRA_OLD, VIDEOASSETTYPE_VERSION_OLD,
                   VIDEOASSETTYPE_EXTRA_OLD));
    if (!m_pDS->eof())
    {
      CLog::LogF(LOGERROR, "invalid itemType values in videoversion or videoversiontype");
      m_pDS->close();
    }

    m_pDS->exec(
        PrepareSQL("UPDATE videoversion SET itemType = itemType + 1  WHERE itemType IN (%i, %i)",
                   VIDEOASSETTYPE_VERSION_OLD, VIDEOASSETTYPE_EXTRA_OLD));
    m_pDS->exec(PrepareSQL(
        "UPDATE videoversiontype SET itemType = itemType + 1  WHERE itemType IN (%i, %i)",
        VIDEOASSETTYPE_VERSION_OLD, VIDEOASSETTYPE_EXTRA_OLD));
  }

  if (iVersion < 135)
  {
    // Fix PVR recording path encoding bug.
    m_pDS->query("SELECT idPath, strPath FROM path WHERE strPath LIKE 'pvr://recordings/%'");
    while (!m_pDS->eof())
    {
      std::string fixedPath{m_pDS->fv(1).get_asString()};
      fixedPath.erase(0, 17); // Omit "pvr://recordings/".

      // Fix special case where ? contained in directory names was treated as URL parameter.
      const size_t pos{fixedPath.find("/?")};
      if (pos != std::string::npos)
        fixedPath.erase(pos, 1);

      std::vector<std::string> segments{StringUtils::Split(fixedPath, "/")};
      for (auto& segment : segments)
        segment = CURL::Encode(segment);

      fixedPath = "pvr://recordings/";
      fixedPath += StringUtils::Join(segments, "/");

      m_pDS2->exec(PrepareSQL("UPDATE path SET strPath='%s' WHERE idPath=%i", fixedPath.c_str(),
                              m_pDS->fv(0).get_asInt()));
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 136)
  {
    m_pDS->exec("ALTER TABLE `sets` ADD strOriginalSet TEXT");

    // Copy current set title for existing sets
    m_pDS->exec("UPDATE `sets` SET strOriginalSet = strSet");
  }

  if (iVersion < 138)
  {
    m_pDS->exec("ALTER TABLE seasons ADD plot TEXT");
  }

  if (iVersion < 139)
  {
    m_pDS->exec("ALTER TABLE movie ADD originalLanguage TEXT");
    m_pDS->exec("ALTER TABLE tvshow ADD originalLanguage TEXT");
  }

  if (iVersion < 140)
  {
    m_pDS->exec("ALTER TABLE tvshow ADD tagLine TEXT");
  }

  if (iVersion < 141)
  {
    // Convert the original language from ISO 639-2/B to BCP-47

    m_pDS->query(
        PrepareSQL("SELECT DISTINCT originalLanguage FROM movie WHERE originalLanguage <> '' "
                   "UNION "
                   "SELECT DISTINCT originalLanguage FROM tvshow WHERE originalLanguage <> ''"));
    while (!m_pDS->eof())
    {
      std::string from = m_pDS->fv(0).get_asString();

      // The current value is an ISO 639-2/B code or a code defined in AS.xml or a language Addon.
      // Convert possible ISO 639-2/B to ISO 639-1 with minimal dependencies on external code
      // The list of ISO 639-1 codes (and their mapping to ISO 639-2 code) is unlikely to change
      // so the output of the dependency should be stable over time.
      std::string iso6392Lower(from);
      StringUtils::Trim(iso6392Lower);

      // Anything with length <> 3 must have come from AS.xml or a language addon and will be left
      // as is.
      if (iso6392Lower.length() == 3)
      {
        StringUtils::ToLower(iso6392Lower);

        // BCP 47 uses the alpha-2 639-1 codes when defined for a language and alpha-3 codes from
        // 639-2/T 639-3 639-5 otherwise.
        //
        // Only few languages have different B and T forms.
        // ALL ISO 639-2/B codes that have a ISO 639-2/T equivalent also have an ISO 639-1
        // equivalent so conversion from B to T doesn't need to be considered - a conversion to
        // ISO 639-1 will happen instead.
        //
        // ISO 639-2/B that do not have an ISO 639-1 equivalent are left alone, as they are either
        // identical to the desired ISO 639-2/T code or unrecognized values that must have come
        // from AS.xml or a language addon. There is no easy way to tell which situation applies.
        if (const auto alpha2 = KODI::LANGUAGE::I18N::Alpha2OfAlpha3B(iso6392Lower))
        {
          const auto to = std::string{*alpha2};
          m_pDS->exec(PrepareSQL("UPDATE movie SET originalLanguage='" + to +
                                 "' WHERE originalLanguage='" + from + "'"));
          m_pDS->exec(PrepareSQL("UPDATE tvshow SET originalLanguage='" + to +
                                 "' WHERE originalLanguage='" + from + "'"));
        }
      }
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 143)
  {
    m_pDS->query("SELECT f.idFile, f.strFilename, f.dateAdded, f.idPath FROM files AS f "
                 "WHERE f.strFilename LIKE 'rar://%' OR f.strFilename LIKE 'zip://%'");

    while (!m_pDS->eof())
    {
      const int idFile = m_pDS->fv(0).get_asInt();
      const std::string oldFile = m_pDS->fv(1).get_asString();
      const std::string oldDate = m_pDS->fv(2).get_asString();
      const int oldIdPath = m_pDS->fv(3).get_asInt();

      // Same prefix length for zip and rar protocols
      constexpr std::size_t protLength{std::char_traits<char>::length("zip://")};
      const std::size_t firstSep{oldFile.find('/', protLength)};
      if (firstSep != std::string::npos)
      {
        const std::size_t lastSep{oldFile.rfind('/')};
        // Convert the case of the encoded part of the url only, append the rest unchanged.
        const std::string newPath{
            KODI::DATABASE::MIGRATION::LowerCaseEncodingV143(oldFile.substr(0, firstSep)) +
            oldFile.substr(firstSep, lastSep + 1 - firstSep)};
        const std::string newFile{oldFile.substr(lastSep + 1)};

        if (!newFile.empty())
        {
          // See if path exists
          int idPath = -1;
          std::string strSQL =
              PrepareSQL("SELECT idPath FROM path WHERE path.strPath = '%s'", newPath.c_str());
          m_pDS2->query(strSQL);
          if (!m_pDS2->eof())
            idPath = m_pDS2->fv(0).get_asInt(); // Existing path
          else
          {
            // Create new path (zip:// etc..) as we still need the original parent path to remain for scanning/hash purposes
            // For example - whilst zip:// still counts as a folder (as the Kodi vfs supports 'files as folders') the hash is taken from the
            //  parent path (the physical folder on disc) - eg. the path to the media might be zip://c:\my movies\movie/movie.zip but the hash
            //  is on c:\my movies\movie - so we need to keep both.
            strSQL = PrepareSQL("INSERT INTO path (idPath, strPath, dateAdded, idParentPath) "
                                "VALUES (NULL, '%s', '%s', %i)",
                                newPath.c_str(), oldDate.c_str(), oldIdPath);
            m_pDS2->exec(strSQL);
            idPath = static_cast<int>(m_pDS2->lastinsertid());
          }

          // Update file with new idPath and filename
          if (idPath > 0)
            m_pDS2->exec(
                PrepareSQL("UPDATE files SET idPath = %i, strFilename = '%s' WHERE idFile = %i",
                           idPath, newFile.c_str(), idFile));
        }
        m_pDS2->close();
      }
      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 144)
  {
    m_pDS->exec("ALTER TABLE streamdetails ADD strHdrDetail text");
  }

  if (iVersion < 145)
  {
    m_pDS->exec("UPDATE streamdetails set strAudioCodec = 'dts' where strAudioCodec = 'dca'");
  }

  if (iVersion < 146)
  {
    constexpr int LOCAL_VIDEODB_ID_EPISODE_RUNTIME = 9;

    // Create indices to speed up the queries below (CVideoDatabaseDDL::CreateIndices() has not been called yet)
    m_pDS->exec("CREATE UNIQUE INDEX ix_episode_file_1 ON episode (idEpisode, idFile)");
    m_pDS->exec("CREATE UNIQUE INDEX id_episode_file_2 ON episode (idFile, idEpisode)");
    m_pDS->exec("CREATE INDEX ix_streamdetails ON streamdetails (idFile)");

    // Create temporary table
    // Avoids MySQL/MariaDB/Sqlite incompatible differences in the later UPDATE and DELETE queries
    m_pDS->exec("CREATE TABLE single_video_streams "
                "(idEpisode INTEGER PRIMARY KEY, idFile INTEGER, iVideoDuration INTEGER, "
                "iTotalStreams INTEGER)");

    // Populate temporary table
    // Find any episode where the duration (c09) is 0 but there is a video stream with a positive duration in streamdetails
    // We don't look for height/width = 0 here as the file may have been played and proper streamdetails derived
    m_pDS->exec(PrepareSQL(
        "INSERT INTO single_video_streams (idEpisode, idFile, iVideoDuration, iTotalStreams) "
        "SELECT e.idEpisode, e.idFile, "
        "  MAX(s.iVideoDuration), "
        "  (SELECT COUNT(*) FROM streamdetails s2 WHERE s2.idFile = e.idFile) "
        "FROM episode e "
        "JOIN streamdetails s ON e.idFile = s.idFile "
        "WHERE (e.c%02d = '0' OR e.c%02d IS NULL) "
        "  AND s.iStreamType = 0 AND s.iVideoDuration > 0 "
        "GROUP BY e.idEpisode, e.idFile",
        LOCAL_VIDEODB_ID_EPISODE_RUNTIME, LOCAL_VIDEODB_ID_EPISODE_RUNTIME));

    // Update the episodes' duration with the value from streamdetails
    m_pDS->exec(PrepareSQL("UPDATE episode "
                           "SET c%02d = (SELECT iVideoDuration FROM single_video_streams AS s "
                           "            WHERE s.idEpisode = episode.idEpisode) "
                           "WHERE idEpisode IN (SELECT idEpisode FROM single_video_streams)",
                           LOCAL_VIDEODB_ID_EPISODE_RUNTIME));

    // Delete any streamdetails where the video height/width are 0 (dummy entry created by scraper)
    m_pDS->exec(PrepareSQL("DELETE FROM streamdetails "
                           "WHERE iVideoHeight = 0 AND iVideoWidth = 0 AND iStreamType = 0 "
                           "  AND idFile IN (SELECT idFile FROM single_video_streams "
                           "                   WHERE iTotalStreams = 1)"));

    // Remove temporary table
    m_pDS->exec("DROP TABLE IF EXISTS single_video_streams");

    // Remove indices
    m_pDS->dropIndex("episode", "ix_episode_file_1");
    m_pDS->dropIndex("episode", "id_episode_file_2");
    m_pDS->dropIndex("streamdetails", "ix_streamdetails");
  }

  if (iVersion < 147)
  {
    constexpr int LOCAL_VIDEODB_ID_BASEPATH = 22;
    constexpr int LOCAL_VIDEODB_ID_PARENTPATHID = 23;
    constexpr int LOCAL_VIDEODB_ID_EPISODE_BASEPATH = 18;
    constexpr int LOCAL_VIDEODB_ID_EPISODE_PARENTPATHID = 19;

    std::unordered_set<int> idPathSet;
    std::unordered_map<int, int> pathMap;

    auto FixParentPath{
        [&](const std::string& table, const std::string& mediaColumnName, int parentPathIdColumn,
            int idMedia, int idParentPath, const std::string& parentPath)
        {
          if (parentPath.empty() || !URIUtils::IsDOSPath(parentPath))
            return;

          std::string newPath{parentPath};
          StringUtils::Replace(newPath, '/', '\\');
          if (newPath == parentPath)
            return;

          int newIdParentPath{idParentPath};
          if (pathMap.contains(idParentPath))
          {
            newIdParentPath = pathMap[idParentPath];
          }
          else
          {
            m_pDS2->query(
                PrepareSQL("SELECT idPath FROM path WHERE strPath = '%s'", newPath.c_str()));
            if (!m_pDS2->eof())
            {
              newIdParentPath = m_pDS2->fv(0).get_asInt();
              pathMap[idParentPath] = newIdParentPath;
            }
            else if (!idPathSet.contains(idParentPath))
            {
              m_pDS2->exec(PrepareSQL("UPDATE path SET strPath = '%s' WHERE idPath = %i",
                                      newPath.c_str(), idParentPath));
              idPathSet.insert(idParentPath);
            }
            m_pDS2->close();
          }

          if (newIdParentPath != idParentPath)
            m_pDS2->exec(PrepareSQL("UPDATE %s SET c%02d = %i WHERE %s = %i", table.c_str(),
                                    parentPathIdColumn, newIdParentPath, mediaColumnName.c_str(),
                                    idMedia));
        }};

    // Movies
    std::string sql{
        PrepareSQL("SELECT m.idMovie, m.c%02d, p.idPath, p.strPath, pp.idPath, pp.strPath "
                   "FROM movie AS m "
                   "JOIN files AS f ON m.idFile = f.idFile "
                   "JOIN path AS p ON f.idPath = p.idPath "
                   "LEFT JOIN path AS pp ON m.c%02d = pp.idPath "
                   "WHERE p.strPath LIKE 'rar://%%'",
                   LOCAL_VIDEODB_ID_BASEPATH, LOCAL_VIDEODB_ID_PARENTPATHID)};
    m_pDS->query(sql);

    while (!m_pDS->eof())
    {
      const int idMovie{m_pDS->fv(0).get_asInt()};
      const std::string basePath{m_pDS->fv(1).get_asString()};
      const int idPath{m_pDS->fv(2).get_asInt()};
      const std::string path{m_pDS->fv(3).get_asString()};
      const int idParentPath{m_pDS->fv(4).get_asInt()};
      const std::string parentPath{m_pDS->fv(5).get_asString()};

      std::string newPath{KODI::DATABASE::MIGRATION::SanitiseUrlEncodingV147(path)};
      if (newPath != path && !idPathSet.contains(idPath))
      {
        // Update rar:// path (in path)
        sql =
            PrepareSQL("UPDATE path SET strPath = '%s' WHERE idPath = %i", newPath.c_str(), idPath);
        m_pDS2->exec(sql);
        idPathSet.insert(idPath);
      }

      if (URIUtils::IsDOSPath(basePath))
      {
        newPath = basePath;
        StringUtils::Replace(newPath, '/', '\\');
        if (newPath != basePath)
        {
          // Update DOS basepath (in movie)
          sql = PrepareSQL("UPDATE movie SET c%02d = '%s' WHERE idMovie = %i",
                           LOCAL_VIDEODB_ID_BASEPATH, newPath.c_str(), idMovie);
          m_pDS2->exec(sql);
        }
      }

      FixParentPath("movie", "idMovie", LOCAL_VIDEODB_ID_PARENTPATHID, idMovie, idParentPath,
                    parentPath);

      m_pDS->next();
    }
    m_pDS->close();

    // Episodes
    sql = PrepareSQL("SELECT e.idEpisode, e.c%02d, p.idPath, p.strPath, pp.idPath, pp.strPath "
                     "FROM episode AS e "
                     "JOIN files AS f ON e.idFile = f.idFile "
                     "JOIN path AS p ON f.idPath = p.idPath "
                     "LEFT JOIN path AS pp ON e.c%02d = pp.idPath "
                     "WHERE e.c%02d LIKE 'rar://%%'",
                     LOCAL_VIDEODB_ID_EPISODE_BASEPATH, LOCAL_VIDEODB_ID_EPISODE_PARENTPATHID,
                     LOCAL_VIDEODB_ID_EPISODE_BASEPATH);
    m_pDS->query(sql);

    while (!m_pDS->eof())
    {
      const int idEpisode{m_pDS->fv(0).get_asInt()};
      const std::string basePath{m_pDS->fv(1).get_asString()};
      const int idPath{m_pDS->fv(2).get_asInt()};
      const std::string path{m_pDS->fv(3).get_asString()};
      const int idParentPath{m_pDS->fv(4).get_asInt()};
      const std::string parentPath{m_pDS->fv(5).get_asString()};

      std::string newPath{KODI::DATABASE::MIGRATION::SanitiseUrlEncodingV147(path)};
      if (newPath != path && !idPathSet.contains(idPath))
      {
        // Update rar:// path (in path)
        sql =
            PrepareSQL("UPDATE path SET strPath = '%s' WHERE idPath = %i", newPath.c_str(), idPath);
        m_pDS2->exec(sql);
        idPathSet.insert(idPath);
      }

      newPath = KODI::DATABASE::MIGRATION::SanitiseUrlEncodingV147(basePath);
      if (newPath != basePath)
      {
        // Update rar:// base path (in episode)
        sql = PrepareSQL("UPDATE episode SET c%02d = '%s' WHERE idEpisode = %i",
                         LOCAL_VIDEODB_ID_EPISODE_BASEPATH, newPath.c_str(), idEpisode);
        m_pDS2->exec(sql);
      }

      FixParentPath("episode", "idEpisode", LOCAL_VIDEODB_ID_EPISODE_PARENTPATHID, idEpisode,
                    idParentPath, parentPath);

      m_pDS->next();
    }
    m_pDS->close();
  }

  if (iVersion < 148)
  {
    m_pDS->exec("ALTER TABLE streamdetails ADD iSource INTEGER DEFAULT 40");
    m_pDS->exec("ALTER TABLE streamdetails ADD iVersion INTEGER DEFAULT 1");
  }

  if (iVersion < 149)
    m_pDS->exec("ALTER TABLE streamdetails ADD iFlags INTEGER DEFAULT 0");

  if (iVersion < 150)
  {
    m_pDS->exec("ALTER TABLE `sets` ADD strSortSet TEXT");
  }

  if (iVersion < 151)
  {
    for (const char* table :
         {"movie", "tvshow", "seasons", "episode", "musicvideo", "sets", "genre", "tag"})
      AddAutoIncrement(table);
  }

  if (iVersion < 152)
  {
    constexpr int VideoAssetType_EXTRA = 2;
    constexpr int VideoAssetTypeOwner_SYSTEM = 0;

    // The kinds of video extra are built-in types of extras, where the rows were empty versions
    for (int id = 40500; id <= 40699; ++id)
    {
      const std::string& type{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id)};
      m_pDS->exec(PrepareSQL(
          "UPDATE videoversiontype SET name = '%s', owner = %i, itemType = %i WHERE id = %i",
          type.c_str(), VideoAssetTypeOwner_SYSTEM, VideoAssetType_EXTRA, id));
    }

    // What an extra of a kind is called is no type
    m_pDS->exec("DELETE FROM videoversiontype WHERE id BETWEEN 40700 AND 40799");
  }

  if (iVersion < 153)
  {
    m_pDS->exec("ALTER TABLE settings ADD Hue float DEFAULT 50");
    m_pDS->exec("ALTER TABLE settings ADD Saturation float DEFAULT 50");
    // gamma was never applied and stored 20, 50 is neutral now
    m_pDS->exec("UPDATE settings SET Gamma=50");
  }

  if (iVersion < 154)
  {
    // Kodi 22 runs the repair below as its v150, so its v150 databases skipped the v150 step above
    if (m_sqlite)
      m_pDS->query("SELECT count(*) FROM pragma_table_info('sets') WHERE name = 'strSortSet'");
    else
      m_pDS->query("SELECT count(*) FROM information_schema.columns "
                   "WHERE table_schema = DATABASE() AND table_name = 'sets' "
                   "AND column_name = 'strSortSet'");
    const bool hasSortSet{m_pDS->fv(0).get_asInt() > 0};
    m_pDS->close();
    if (!hasSortSet)
      m_pDS->exec("ALTER TABLE `sets` ADD strSortSet TEXT");

    KODI::DATABASE::MIGRATION::RepairVideoAssetTypesV154(*this, *m_pDS, *m_pDS2, iVersion);
  }

  if (iVersion < 155)
  {
    KODI::DATABASE::CVideoDatabaseDDL::CreateContentGeometryTable(*this);

    m_pDS->exec("ALTER TABLE settings ADD COLUMN DeclaredAspect float");
    m_pDS->exec("ALTER TABLE settings ADD COLUMN DeclaredOn text");
    m_pDS->exec("ALTER TABLE settings ADD COLUMN DetectedWhenDeclared float");
  }

  if (iVersion < 157)
  {
    m_pDS->exec("ALTER TABLE settings RENAME TO settingsold");
    m_pDS->exec(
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
        "DeclaredAspect float, DeclaredOn text, DetectedWhenDeclared float)");
    m_pDS->exec("INSERT INTO settings SELECT idFile, Deinterlace, ViewMode, PixelRatio, "
                "VerticalShift, AudioStream, SubtitleStream, SubtitleDelay, SubtitlesOn, "
                "Brightness, Contrast, Gamma, VolumeAmplification, AudioDelay, ResumeTime, "
                "Sharpness, NoiseReduction, NonLinStretch, PostProcess, ScalingMethod, "
                "DeinterlaceMode, StereoMode, StereoInvert, VideoStream, TonemapMethod, "
                "TonemapParam, Orientation, CenterMixLevel, Hue, Saturation, DeclaredAspect, "
                "DeclaredOn, DetectedWhenDeclared FROM settingsold");
    m_pDS->exec("DROP TABLE settingsold");

    KODI::DATABASE::MIGRATION::StoreStreamLanguagesAsTagsV157(*this, *m_pDS, *m_pDS2);
  }

  // The upgrades from 157 can be run again over their own work: on MySQL every DDL statement
  // commits the open transaction first, and CDatabaseManager runs the upgrade again, in place, on
  // the copy an interrupted one left behind. Each step therefore adds only the columns not yet
  // there, runs its data statements after all its DDL, so that they are committed together, and
  // runs them only when no committed run of them is found.
  const auto hasColumn = [this](const char* table, const char* column)
  {
    if (m_sqlite)
      m_pDS->query(PrepareSQL("SELECT count(*) FROM pragma_table_info('%s') WHERE name = '%s'",
                              table, column));
    else
      m_pDS->query(PrepareSQL("SELECT count(*) FROM information_schema.columns "
                              "WHERE table_schema = DATABASE() AND table_name = '%s' "
                              "AND column_name = '%s'",
                              table, column));
    const bool has{m_pDS->fv(0).get_asInt() > 0};
    m_pDS->close();
    return has;
  };
  const auto addColumn = [this, &hasColumn](const char* table, const char* column, const char* type)
  {
    if (!hasColumn(table, column))
      m_pDS->exec(PrepareSQL("ALTER TABLE %s ADD %s %s", table, column, type));
  };

  if (iVersion < 158)
  {
    // idVersion uniquely identifies a (media item, file) pair so that one file can hold
    // several media items (eg. multi-episode files) and one media item several files (versions)

    // A run interrupted between the drop of the old table and the rename leaves the rebuilt
    // table as the only copy of the version links, which this run renames rather than discards
    if (!hasColumn("videoversion", "idVersion"))
    {
      if (hasColumn("videoversion", "idFile"))
      {
        m_pDS->exec("DROP TABLE IF EXISTS videoversion_new");
        m_pDS->exec("CREATE TABLE videoversion_new "
                    "(idVersion INTEGER PRIMARY KEY, idFile INTEGER, idMedia INTEGER, "
                    "media_type TEXT, itemType INTEGER, idType INTEGER)");
        m_pDS->exec("INSERT INTO videoversion_new (idFile, idMedia, media_type, itemType, idType) "
                    "SELECT idFile, idMedia, media_type, itemType, idType FROM videoversion "
                    "ORDER BY idFile");
        m_pDS->exec("DROP TABLE videoversion");
      }
      m_pDS->exec("ALTER TABLE videoversion_new RENAME TO videoversion");
    }

    // Bookmarks, stream details and playback settings become owned by a (media item, file) pair
    // instead of a file alone
    addColumn("bookmark", "idVersion", "INTEGER");
    addColumn("streamdetails", "idVersion", "INTEGER");
    addColumn("settings", "idVersion", "INTEGER");

    // The data below runs until the next step adds videoversion.filePath, which commits it on
    // MySQL. Run after that step, it would give the versions collapsed onto a container the
    // container's own rows. A run interrupted between the commit and the column runs it again,
    // which changes nothing.
    if (!hasColumn("videoversion", "filePath"))
    {
      constexpr int VideoAssetType_VERSION = 1;
      constexpr int VIDEO_VERSION_ID_DEFAULT = 40400;
      constexpr int LOCAL_VIDEODB_ID_EPISODE_BOOKMARK = 17;
      constexpr int CBookmark_STANDARD = 0;
      constexpr int CBookmark_RESUME = 1;
      constexpr int CBookmark_EPISODE = 2;

      // Temporary indices for the seeding guards and correlated backfills below
      // (indices are offline during migration - CVideoDatabaseDDL::CreateIndices() runs after)
      m_pDS->exec("CREATE INDEX ix_migration_videoversion ON videoversion (idFile)");
      m_pDS->exec(PrepareSQL("CREATE INDEX ix_migration_episode_bookmark ON episode (c%02d)",
                             LOCAL_VIDEODB_ID_EPISODE_BOOKMARK));

      // Remove rows whose owning movie or file no longer exists, so per-file version
      // resolution cannot pick up a stale row
      m_pDS->exec("DELETE FROM videoversion WHERE media_type='movie' "
                  "AND idMedia NOT IN (SELECT idMovie FROM movie)");
      m_pDS->exec("DELETE FROM videoversion WHERE idFile NOT IN (SELECT idFile FROM files)");

      m_pDS->exec(
          PrepareSQL("INSERT INTO videoversion (idFile, idMedia, media_type, itemType, idType) "
                     "SELECT idFile, idEpisode, 'episode', %i, %i FROM episode "
                     "WHERE NOT EXISTS (SELECT 1 FROM videoversion vv WHERE "
                     "vv.idFile=episode.idFile AND vv.idMedia=episode.idEpisode AND "
                     "vv.media_type='episode')",
                     VideoAssetType_VERSION, VIDEO_VERSION_ID_DEFAULT));
      m_pDS->exec(
          PrepareSQL("INSERT INTO videoversion (idFile, idMedia, media_type, itemType, idType) "
                     "SELECT idFile, idMVideo, 'musicvideo', %i, %i FROM musicvideo "
                     "WHERE NOT EXISTS (SELECT 1 FROM videoversion vv WHERE "
                     "vv.idFile=musicvideo.idFile AND vv.idMedia=musicvideo.idMVideo AND "
                     "vv.media_type='musicvideo')",
                     VideoAssetType_VERSION, VIDEO_VERSION_ID_DEFAULT));

      // Episode bookmarks were linked to their episode through the episode's bookmark id column,
      // which the version link replaces. The column is cleared below, so a bookmark attributed
      // by an earlier run keeps its version.
      m_pDS->exec(PrepareSQL("UPDATE bookmark SET idVersion="
                             "(SELECT vv.idVersion FROM videoversion vv"
                             " JOIN episode e ON e.idEpisode=vv.idMedia AND vv.media_type='episode'"
                             " AND vv.idFile=bookmark.idFile"
                             " WHERE e.c%02d=bookmark.idBookmark LIMIT 1) "
                             "WHERE type=%i AND idVersion IS NULL",
                             LOCAL_VIDEODB_ID_EPISODE_BOOKMARK, CBookmark_EPISODE));
      m_pDS->exec(PrepareSQL("UPDATE episode SET c%02d=NULL", LOCAL_VIDEODB_ID_EPISODE_BOOKMARK));

      // Bookmarks of files holding a single media item
      m_pDS->exec("UPDATE bookmark SET idVersion="
                  "(SELECT vv.idVersion FROM videoversion vv WHERE vv.idFile=bookmark.idFile) "
                  "WHERE idVersion IS NULL "
                  "AND (SELECT COUNT(1) FROM videoversion vv2 WHERE vv2.idFile=bookmark.idFile)=1");

      // A resume point of a file holding several media items cannot be attributed to any one
      // of them: its player state names a disc title or playlist, not the media item. Copying
      // it to each would leave every item but one resuming into another item's content, with
      // nothing to tell them apart, so it is dropped instead - the item that was watched
      // restarts from the beginning. Files not linked to any media item keep theirs.
      m_pDS->exec(PrepareSQL("DELETE FROM bookmark WHERE idVersion IS NULL AND type=%i "
                             "AND idFile IN (SELECT idFile FROM videoversion)",
                             CBookmark_RESUME));

      // Stream details of a file become owned by each media item on it, as a scan records
      // them. Files not linked to any media item keep theirs.
      m_pDS->exec(
          "UPDATE streamdetails SET idVersion="
          "(SELECT vv.idVersion FROM videoversion vv WHERE vv.idFile=streamdetails.idFile) "
          "WHERE (SELECT COUNT(1) FROM videoversion vv2 WHERE vv2.idFile=streamdetails.idFile)=1");
      m_pDS->exec(
          "INSERT INTO streamdetails (idFile, iStreamType, strVideoCodec, fVideoAspect, "
          "iVideoWidth, iVideoHeight, strAudioCodec, iAudioChannels, strAudioLanguage, "
          "strSubtitleLanguage, iVideoDuration, strStereoMode, strVideoLanguage, strHdrType, "
          "strHdrDetail, iSource, iVersion, iFlags, idVersion) "
          "SELECT sd.idFile, sd.iStreamType, sd.strVideoCodec, sd.fVideoAspect, sd.iVideoWidth, "
          "sd.iVideoHeight, sd.strAudioCodec, sd.iAudioChannels, sd.strAudioLanguage, "
          "sd.strSubtitleLanguage, sd.iVideoDuration, sd.strStereoMode, sd.strVideoLanguage, "
          "sd.strHdrType, sd.strHdrDetail, sd.iSource, sd.iVersion, sd.iFlags, vv.idVersion "
          "FROM streamdetails sd JOIN videoversion vv ON vv.idFile=sd.idFile "
          "WHERE sd.idVersion IS NULL");
      m_pDS->exec("DELETE FROM streamdetails WHERE idVersion IS NULL "
                  "AND idFile IN (SELECT idFile FROM videoversion)");

      // Playback settings follow the same ownership model as stream details
      m_pDS->exec(
          "UPDATE settings SET idVersion="
          "(SELECT vv.idVersion FROM videoversion vv WHERE vv.idFile=settings.idFile) "
          "WHERE (SELECT COUNT(1) FROM videoversion vv2 WHERE vv2.idFile=settings.idFile)=1");

      // The settings and chapter bookmarks of a file holding several media items were used by
      // each of them, and a version reads only its own: each takes a copy. The file keeps its
      // own, for when it is played as itself. A version that has its copy is not given another.
      constexpr const char* settingsColumns{
          "Deinterlace, ViewMode, PixelRatio, VerticalShift, AudioStream, SubtitleStream, "
          "SubtitleDelay, SubtitlesOn, Brightness, Contrast, Gamma, VolumeAmplification, "
          "AudioDelay, ResumeTime, Sharpness, NoiseReduction, NonLinStretch, PostProcess, "
          "ScalingMethod, DeinterlaceMode, StereoMode, StereoInvert, VideoStream, TonemapMethod, "
          "TonemapParam, Orientation, CenterMixLevel, Hue, Saturation, DeclaredAspect, "
          "DeclaredOn, DetectedWhenDeclared"};
      m_pDS->exec(PrepareSQL("INSERT INTO settings (idFile, %s, idVersion) "
                             "SELECT s.idFile, %s, vv.idVersion FROM settings s "
                             "JOIN videoversion vv ON vv.idFile=s.idFile "
                             "WHERE s.idVersion IS NULL AND NOT EXISTS "
                             "(SELECT 1 FROM settings own WHERE own.idVersion=vv.idVersion)",
                             settingsColumns, settingsColumns));
      m_pDS->exec(PrepareSQL(
          "INSERT INTO bookmark (idFile, timeInSeconds, totalTimeInSeconds, thumbNailImage, "
          "player, playerState, type, idVersion) "
          "SELECT b.idFile, b.timeInSeconds, b.totalTimeInSeconds, b.thumbNailImage, b.player, "
          "b.playerState, b.type, vv.idVersion FROM bookmark b "
          "JOIN videoversion vv ON vv.idFile=b.idFile "
          "WHERE b.idVersion IS NULL AND b.type=%i AND NOT EXISTS "
          "(SELECT 1 FROM bookmark own WHERE own.idVersion=vv.idVersion AND own.type=b.type "
          "AND own.timeInSeconds=b.timeInSeconds)",
          CBookmark_STANDARD));

      m_pDS->dropIndex("videoversion", "ix_migration_videoversion");
      m_pDS->dropIndex("episode", "ix_migration_episode_bookmark");
    }
  }

  if (iVersion < 159)
  {
    constexpr int VideoAssetType_VERSION = 1;
    constexpr int CBookmark_RESUME = 1;

    // filePath will hold the vfs path of a media item within its physical file
    // (eg. a bluray:// playlist or archive member). Empty rather than NULL, so
    // lookups by filePath match plain files. Added first, as the step above tests for it.
    addColumn("videoversion", "filePath", "TEXT");
    // The default version of a media item, replacing the movie table's file id
    // as the discriminator once several versions can share one physical file
    addColumn("videoversion", "isDefault", "bool");
    // Per-version watched state, see below
    addColumn("videoversion", "playCount", "INTEGER");
    addColumn("videoversion", "lastPlayed", "TEXT");

    // The data below gives every version a filePath, and is committed as one unit. A version
    // with a filePath shows that it ran: what it leaves can't tell which play counts, art ids
    // and files it has already moved.
    m_pDS->query("SELECT COUNT(1) FROM videoversion WHERE filePath IS NOT NULL");
    const bool migrated{m_pDS->fv(0).get_asInt() > 0};
    m_pDS->close();
    if (!migrated)
    {
      // Temporary indices for the correlated statements below (indices are offline during
      // migration - CVideoDatabaseDDL::CreateIndices() runs after)
      m_pDS->exec("CREATE INDEX ix_migration_vvfile ON videoversion (idFile)");
      m_pDS->exec("CREATE INDEX ix_migration_vvmedia ON videoversion (idMedia, media_type(20))");

      // The vfs file rows (a bluray:// playlist or an archive member) that a media item has, which
      // the collapse below moves onto their physical containers. One that no media item has keeps
      // a row of its own, with the playback state the Files view reads, as at runtime. In file
      // order, so that a container the collapse adds is dated by its first member on any database.
      m_pDS->query("SELECT f.idFile, f.strFilename, p.strPath, f.dateAdded, f.playCount, "
                   "f.lastPlayed FROM files f JOIN path p ON p.idPath=f.idPath "
                   "WHERE (p.strPath LIKE 'bluray://%' OR p.strPath LIKE 'rar://%' OR "
                   "p.strPath LIKE 'zip://%' OR p.strPath LIKE 'apk://%' OR "
                   "p.strPath LIKE 'archive://%') "
                   "AND EXISTS (SELECT 1 FROM videoversion vv WHERE vv.idFile=f.idFile) "
                   "AND f.strFilename NOT LIKE 'stack://%' ORDER BY f.idFile");

      struct VfsFile
      {
        int idFile;
        std::string vfsPath;
        std::string dateAdded;
        std::string playCount;
        std::string lastPlayed;
      };
      std::vector<VfsFile> vfsFiles;
      while (!m_pDS->eof())
      {
        vfsFiles.emplace_back(m_pDS->fv(0).get_asInt(),
                              m_pDS->fv(2).get_asString() + m_pDS->fv(1).get_asString(),
                              m_pDS->fv(3).get_asString(),
                              m_pDS->fv(4).get_isNull() ? "" : m_pDS->fv(4).get_asString(),
                              m_pDS->fv(5).get_asString());
        m_pDS->next();
      }
      m_pDS->close();

      // The collapse looks rows up by file a dozen times per vfs row, and its containers by path
      struct MigrationIndex
      {
        const char* name;
        const char* table;
        const char* columns;
      };
      constexpr MigrationIndex collapseIndices[]{
          {"ix_migration_path", "path", "strPath(255)"},
          {"ix_migration_files", "files", "idPath, strFilename(255)"},
          {"ix_migration_bookmark", "bookmark", "idFile"},
          {"ix_migration_streamdetails", "streamdetails", "idFile"},
          {"ix_migration_settings", "settings", "idFile"},
          {"ix_migration_stacktimes", "stacktimes", "idFile"},
          {"ix_migration_movie", "movie", "idFile"},
          {"ix_migration_episode", "episode", "idFile"},
          {"ix_migration_musicvideo", "musicvideo", "idFile"},
      };
      if (!vfsFiles.empty())
      {
        for (const auto& index : collapseIndices)
          m_pDS->exec(
              PrepareSQL("CREATE INDEX %s ON %s (%s)", index.name, index.table, index.columns));
      }

      // No DDL from here until the indices are dropped, so that MySQL commits the data as one unit

      m_pDS->exec("UPDATE videoversion SET filePath='' WHERE filePath IS NULL");

      m_pDS->exec("UPDATE videoversion SET isDefault=1 "
                  "WHERE isDefault IS NULL AND media_type IN ('episode','musicvideo')");
      m_pDS->exec("UPDATE videoversion SET isDefault=1 "
                  "WHERE isDefault IS NULL AND media_type='movie' AND EXISTS "
                  "(SELECT 1 FROM movie WHERE movie.idMovie=videoversion.idMedia AND "
                  "movie.idFile=videoversion.idFile)");
      m_pDS->exec("UPDATE videoversion SET isDefault=0 WHERE isDefault IS NULL");
      // safety net: a movie whose file id matched no version row would otherwise have no
      // default version and disappear from the default view queries
      m_pDS->exec(PrepareSQL(
          "UPDATE videoversion SET isDefault=1 WHERE idVersion IN "
          "(SELECT idVersion FROM (SELECT MIN(idVersion) AS idVersion FROM videoversion "
          "WHERE media_type='movie' AND itemType=%i GROUP BY idMedia HAVING SUM(isDefault)=0) "
          "AS sub)",
          VideoAssetType_VERSION));
      // the default version's file is the movie's file
      m_pDS->exec("UPDATE movie SET idFile=(SELECT vv.idFile FROM videoversion vv WHERE "
                  "vv.idMedia=movie.idMovie AND vv.media_type='movie' AND vv.isDefault=1 LIMIT 1) "
                  "WHERE EXISTS (SELECT 1 FROM videoversion vv WHERE vv.idMedia=movie.idMovie "
                  "AND vv.media_type='movie' AND vv.isDefault=1 AND vv.idFile<>movie.idFile)");

      // Per-version watched state, materialized from the file so that versions sharing a
      // physical file do not inherit each other's state through the file afterwards:
      // for a version, NULL means unwatched, not unknown. A play count is worth keeping even
      // where it cannot be attributed to one media item on the file, since that is the state
      // every one of them displayed before. lastPlayed is carried over for the media item a
      // file belongs to alone, and otherwise only alongside a play count: on a file holding
      // several items it preserves no watched state of its own and would date all of them to
      // the one that was played. The collapse below has not run yet, so a version row still
      // points at its own vfs file and a count of one means the file belongs to it alone.
      m_pDS->exec("UPDATE videoversion SET playCount="
                  "(SELECT f.playCount FROM files f WHERE f.idFile=videoversion.idFile)");
      m_pDS->exec("UPDATE videoversion SET lastPlayed="
                  "(SELECT f.lastPlayed FROM files f WHERE f.idFile=videoversion.idFile) "
                  "WHERE playCount IS NOT NULL OR idFile IN (SELECT idFile FROM (SELECT idFile "
                  "FROM videoversion GROUP BY idFile HAVING COUNT(1)=1) AS single)");

      // Version art becomes keyed by the version id: the file id stops identifying
      // a version once several versions can share one physical file
      m_pDS->exec("DELETE FROM art WHERE media_type='videoversion' AND media_id NOT IN "
                  "(SELECT idFile FROM videoversion WHERE media_type='movie')");
      m_pDS->exec("UPDATE art SET media_id="
                  "(SELECT vv.idVersion FROM videoversion vv WHERE vv.idFile=art.media_id AND "
                  "vv.media_type='movie' LIMIT 1) "
                  "WHERE media_type='videoversion'");

      // Collapse the vfs file rows of media items onto their physical containers: the vfs path of
      // each media item moves to its version row and the file's watched state to the version
      // columns, so one disc or archive is one file regardless of how many media items it holds.
      // A removable disc keeps a files row per playlist.
      // The collapse depends on live path handling (AddPath, SplitPath, GetDiscFile,
      // CURL) against this file's minimal-dependency policy: deriving physical
      // containers without the vfs machinery is not practical, and these mappings are
      // stable by design
      for (const auto& file : vfsFiles)
      {
        if (URIUtils::IsBlurayPath(file.vfsPath) &&
            CURL(CURL(file.vfsPath).GetHostName()).IsProtocol("removable"))
          continue;

        const std::string physical{URIUtils::IsBlurayPath(file.vfsPath)
                                       ? URIUtils::GetDiscFile(file.vfsPath)
                                       : CURL(file.vfsPath).GetHostName()};
        if (physical.empty())
          continue;

        std::string physPath;
        std::string physName;
        SplitPath(physical, physPath, physName);

        const int idPhysPath{AddPath(physPath, URIUtils::GetParentPath(physPath))};
        if (idPhysPath < 0)
          continue;

        int idPhysFile{-1};
        m_pDS2->query(PrepareSQL("SELECT idFile FROM files WHERE strFileName='%s' AND idPath=%i",
                                 physName.c_str(), idPhysPath));
        if (!m_pDS2->eof())
          idPhysFile = m_pDS2->fv(0).get_asInt();
        m_pDS2->close();
        if (idPhysFile < 0)
        {
          // the container keeps the file-level watched state for file-level listings
          std::string insertSql{PrepareSQL(
              "INSERT INTO files (idFile, idPath, strFileName, dateAdded, playCount, lastPlayed) "
              "VALUES(NULL, %i, '%s', '%s', ",
              idPhysPath, physName.c_str(), file.dateAdded.c_str())};
          insertSql +=
              file.playCount.empty() ? "NULL" : PrepareSQL("%i", std::atoi(file.playCount.c_str()));
          insertSql += ", ";
          insertSql +=
              file.lastPlayed.empty() ? "NULL" : PrepareSQL("'%s'", file.lastPlayed.c_str());
          insertSql += ")";
          m_pDS2->exec(insertSql);
          idPhysFile = static_cast<int>(m_pDS2->lastinsertid());
        }
        else if (!file.playCount.empty() || !file.lastPlayed.empty())
        {
          // several vfs rows can fold onto one container: any watched wins, latest play wins
          std::string mergeSql{"UPDATE files SET "};
          if (!file.playCount.empty())
            mergeSql +=
                PrepareSQL("playCount=CASE WHEN COALESCE(playCount, 0) < %i THEN %i ELSE "
                           "playCount END",
                           std::atoi(file.playCount.c_str()), std::atoi(file.playCount.c_str()));
          if (!file.lastPlayed.empty())
          {
            if (!file.playCount.empty())
              mergeSql += ", ";
            mergeSql += PrepareSQL("lastPlayed=CASE WHEN COALESCE(lastPlayed, '') < '%s' THEN "
                                   "'%s' ELSE lastPlayed END",
                                   file.lastPlayed.c_str(), file.lastPlayed.c_str());
          }
          mergeSql += PrepareSQL(" WHERE idFile=%i", idPhysFile);
          m_pDS2->exec(mergeSql);
        }

        // The vfs row's own state goes with the row: the step above gave its media items theirs,
        // and on the container it would become the state the container is played with as itself
        for (const char* table : {"settings", "bookmark", "streamdetails"})
          m_pDS2->exec(PrepareSQL("DELETE FROM %s WHERE idFile=%i AND idVersion IS NULL", table,
                                  file.idFile));

        // the versions' watched state was already materialized from their files above
        m_pDS2->exec(PrepareSQL("UPDATE videoversion SET idFile=%i, filePath='%s' WHERE idFile=%i",
                                idPhysFile, file.vfsPath.c_str(), file.idFile));
        for (const char* table : {"bookmark", "streamdetails", "settings"})
          m_pDS2->exec(PrepareSQL("UPDATE %s SET idFile=%i WHERE idFile=%i", table, idPhysFile,
                                  file.idFile));
        // stacktimes is unique on idFile; a container cannot receive a second row
        m_pDS2->query(PrepareSQL("SELECT 1 FROM stacktimes WHERE idFile=%i", idPhysFile));
        const bool physHasStackTimes{m_pDS2->num_rows() > 0};
        m_pDS2->close();
        if (physHasStackTimes)
          m_pDS2->exec(PrepareSQL("DELETE FROM stacktimes WHERE idFile=%i", file.idFile));
        else
          m_pDS2->exec(PrepareSQL("UPDATE stacktimes SET idFile=%i WHERE idFile=%i", idPhysFile,
                                  file.idFile));
        for (const char* table : {"movie", "episode", "musicvideo"})
          m_pDS2->exec(PrepareSQL("UPDATE %s SET idFile=%i WHERE idFile=%i", table, idPhysFile,
                                  file.idFile));
        // content geometry is per file and is not carried to the container (no triggers run
        // during the update, so the row would be left behind)
        m_pDS2->exec(PrepareSQL("DELETE FROM contentgeometry WHERE idFile=%i", file.idFile));

        m_pDS2->exec(PrepareSQL("DELETE FROM files WHERE idFile=%i", file.idFile));
      }

      // Each list is read once: the base path columns have no index here, and compared row by
      // row they took most of the step on a large library
      if (!vfsFiles.empty())
        m_pDS->exec("DELETE FROM path WHERE (strPath LIKE 'bluray://%' OR strPath LIKE 'rar://%' "
                    "OR strPath LIKE 'zip://%' OR strPath LIKE 'apk://%' OR "
                    "strPath LIKE 'archive://%') "
                    "AND (strContent IS NULL OR strContent = '') "
                    "AND (strSettings IS NULL OR strSettings = '') "
                    "AND idPath NOT IN (SELECT idPath FROM files WHERE idPath IS NOT NULL) "
                    "AND idPath NOT IN "
                    "(SELECT idPath FROM tvshowlinkpath WHERE idPath IS NOT NULL) "
                    "AND idPath NOT IN (SELECT c23 FROM movie WHERE c23 IS NOT NULL) "
                    "AND idPath NOT IN (SELECT c19 FROM episode WHERE c19 IS NOT NULL) "
                    "AND idPath NOT IN (SELECT c14 FROM musicvideo WHERE c14 IS NOT NULL)");

      // Remove duplicate resume points, keeping the newest. Storing a resume point replaces the
      // one before it, so a second one was added by something that missed the first, and the
      // newer one is where playback last stopped.
      m_pDS->exec(
          PrepareSQL("DELETE FROM bookmark WHERE type=%i AND idBookmark NOT IN "
                     "(SELECT idBookmark FROM (SELECT MAX(idBookmark) AS idBookmark FROM bookmark "
                     "WHERE type=%i GROUP BY idFile, idVersion) AS sub)",
                     CBookmark_RESUME, CBookmark_RESUME));

      if (!vfsFiles.empty())
      {
        for (const auto& index : collapseIndices)
          m_pDS->dropIndex(index.table, index.name);
      }
      m_pDS->dropIndex("videoversion", "ix_migration_vvfile");
      m_pDS->dropIndex("videoversion", "ix_migration_vvmedia");
    }
  }
}

int CVideoDatabase::GetSchemaVersion() const
{
  return 159;
}
