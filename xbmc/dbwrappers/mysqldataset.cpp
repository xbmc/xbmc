/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "mysqldataset.h"

#include "DatabaseManager.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "messaging/ApplicationMessenger.h"
#include "network/DNSNameCache.h"
#include "network/WakeOnAccess.h"
#include "utils/Set.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#ifdef HAS_MYSQL
#include <mysql/errmsg.h>
#elif defined(HAS_MARIADB)
#include <errmsg.h>
#endif

#ifdef TARGET_POSIX
#include "platform/posix/ConvUtils.h"
#endif

#ifdef TARGET_LINUX
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

namespace
{
constexpr int MYSQL_OK = 0;
constexpr int ER_BAD_DB_ERROR = 1049;

/*!
 \brief Whether waiting for the server blocks the user interface.

 Other threads can wait. A scan, for example, has to get through a short network failure, as it
 would lose what it is about to write.
 */
bool BlocksUserInterface()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  return messenger && messenger->IsProcessThread();
}

/*!
 \brief Remembers the servers that stopped answering.

 Each database object opens its own connection. Without this, one action in the user interface waits
 for the connect timeout several times in a row.
 */
class CUnreachableServers
{
public:
  bool IsPaused(const std::string& server)
  {
    std::unique_lock lock(m_mutex);
    const auto it = m_servers.find(server);
    return it != m_servers.end() && std::chrono::steady_clock::now() < it->second;
  }

  void Connected(const std::string& server)
  {
    std::unique_lock lock(m_mutex);
    m_servers[server] = {};
  }

  //! \brief Only pauses a server that was connected before: at startup it may still be starting.
  void TimedOut(const std::string& server)
  {
    std::unique_lock lock(m_mutex);
    const auto it = m_servers.find(server);
    if (it != m_servers.end())
      it->second = std::chrono::steady_clock::now() + PAUSE;
  }

private:
  static constexpr std::chrono::seconds PAUSE{10};

  std::mutex m_mutex;
  std::map<std::string, std::chrono::steady_clock::time_point> m_servers;
};

CUnreachableServers unreachableServers;

/*!
 \brief Have the system end a connection whose server can't be reached any more.

 Without this, a query can wait for minutes after the server was switched off or the network failed.
 A server that is busy with a long query still acknowledges, so this doesn't limit a query's time.
 Only for connections that are opened on the main thread, see BlocksUserInterface().
 */
void DetectUnreachableServer([[maybe_unused]] MYSQL* conn)
{
#if defined(TARGET_LINUX) && defined(TCP_USER_TIMEOUT)
#ifdef HAS_MARIADB
  const auto fd = mysql_get_socket(conn);
#else
  const auto fd = conn->net.fd;
#endif
  constexpr int on{1};
  constexpr int probeSecs{2}; // also notice it while waiting for a result
  constexpr unsigned int timeoutMs{10000}; // without any acknowledgement
  // A connection through a local socket doesn't have these options and doesn't need them
  if (setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &timeoutMs, sizeof(timeoutMs)) == 0)
  {
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &probeSecs, sizeof(probeSecs));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &probeSecs, sizeof(probeSecs));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  }
#endif
}

#define DEF_CHARSET "utf8mb4"
#define DEF_COLLATION "utf8mb4_general_ci"
constexpr std::string_view SQL_CHARSET_COLLATION =
    "CHARACTER SET " DEF_CHARSET " COLLATE " DEF_COLLATION;

// MariaDB 10.x version number prefix hack to trick MySQL 5.5 replication slaves into working
// see https://jira.mariadb.org/browse/MDEV-4088
constexpr std::string_view MARIADB_10_HACK_PREFIX = "5.5.5-";

// Minimum MySQL and MariaDB versions required for the default large index size needed by utf8mb4
constexpr std::string_view MIN_MYSQL_STR = "5.7.9";
constexpr std::string_view MIN_MARIADB_STR = "10.2.5";

// Fallback storage engine when the server default storage engine is not usable.
constexpr std::string_view DEFAULT_STORAGE_ENGINE = "InnoDB";

struct MySQLDbVersion
{
  auto operator<=>(const MySQLDbVersion& other) const = default;

  // the field order is important for the compiler-generated comparison operators
  unsigned int m_major{0};
  unsigned int m_minor{0};
  unsigned int m_patch{0};
};

MySQLDbVersion VersionNumber(std::string_view str)
{
  // Expected format: xx.yy.zz
  MySQLDbVersion version;
  const char* end{str.data() + str.size()};

  auto res = std::from_chars(str.data(), end, version.m_major);
  if (res.ec != std::errc{} || res.ptr == end)
    return version;

  res = std::from_chars(res.ptr + 1, end, version.m_minor);
  if (res.ec != std::errc{} || res.ptr == end)
    return version;

  res = std::from_chars(res.ptr + 1, end, version.m_patch);

  return version;
}

/*!
 * \brief Validation of unquoted identifiers
 * \param id Identifier to validate
 * \return true = valid, false = not valid
 */
bool IsValidIdentifier(std::string_view id)
{
  if (id.size() > 64)
    return false;

  return std::ranges::all_of(id, [](char c)
                             { return StringUtils::isasciialphanum(c) || c == '_' || c == '$'; });
}

/*!
 * \brief Storage engines that must never be used for Kodi databases.
 *        All names must be in lower case.
 * MyISAM: maximum index key length too low for the utf8mb4 character set
 */
constexpr auto BLACKLISTED_ENGINES = make_set<std::string_view>({"myisam"});

constexpr bool isLowercaseString(std::string_view w)
{
  return std::ranges::all_of(w, [](char c) { return StringUtils::isasciilowercaseletter(c); });
}
static_assert(std::ranges::all_of(BLACKLISTED_ENGINES,
                                  [](std::string_view t) { return isLowercaseString(t); }),
              "all engines must be in lower case");

bool IsBlacklistedEngine(std::string_view engine)
{
  return BLACKLISTED_ENGINES.contains(StringUtils::ToLower(engine));
}
} // unnamed namespace

namespace dbiplus
{
using enum dsStates;

//************* MysqlDatabase implementation ***************

MysqlDatabase::MysqlDatabase()
{
  active = false;
  error = "Unknown database error"; // S_NO_CONNECTION;
  host = "localhost";
  port = "3306";
  db = "mysql";
  login = "root";
  passwd = "null";
}

MysqlDatabase::~MysqlDatabase()
{
  disconnect();
}

Dataset* MysqlDatabase::CreateDataset()
{
  return new MysqlDataset(this);
}

int MysqlDatabase::status()
{
  if (active == false)
    return DB_CONNECTION_NONE;
  return DB_CONNECTION_OK;
}

int MysqlDatabase::setErr(int err_code, const char* qry)
{
  if (err_code == MYSQL_OK)
  {
    error = "Success";
  }
  else
  {
    const unsigned int err = mysql_errno(conn);
    if (err != static_cast<unsigned int>(err_code))
      CLog::LogF(LOGERROR,
                 "setErr was not called immediately after the error happened (function return code "
                 "{}, mysql_errno {})",
                 err_code, err);

    const char* errMsg = mysql_error(conn);

    error = StringUtils::Format("MySQL error {} ({}): {}", err_code, mysql_sqlstate(conn),
                                *errMsg != 0 ? errMsg : "unknown error");
  }
  error = "[" + db + "] " + error;
  error += "\nQuery: ";
  error += qry;
  error += "\n";
  return err_code;
}

void MysqlDatabase::configure_connection()
{
  // MySQL 5.7.5+: See #8393
  std::string sqlcmd{
      "SET SESSION sql_mode = (SELECT REPLACE(@@SESSION.sql_mode,'ONLY_FULL_GROUP_BY',''))"};
  // MariaDB reads some views slower with derived tables merged
  if (std::string_view(mysql_get_server_info(conn)).find("MariaDB") != std::string_view::npos)
    sqlcmd += ", SESSION optimizer_switch = 'derived_merge=off'";
  const int ret = mysql_real_query(conn, sqlcmd.c_str(), sqlcmd.size());
  if (ret != MYSQL_OK)
    throw DbErrors("Can't configure the session: '%s' (%d)", db.c_str(), ret);
}

int MysqlDatabase::connect(bool create_new)
{
  if (host.empty() || db.empty())
    return DB_CONNECTION_NONE;

  if (!StringUtils::EqualsNoCase(host, "localhost"))
  {
    std::string resolvedHost;

    if (!CServiceBroker::GetDNSNameCache()->Lookup(host, resolvedHost))
      return DB_CONNECTION_NONE;

    if (host != resolvedHost)
    {
      static std::string lastHost;
      static std::string lastResolvedHost;

      if (host != lastHost || resolvedHost != lastResolvedHost)
      {
        CLog::LogF(LOGDEBUG, "Replacing configured host {} with resolved host {}", host,
                   resolvedHost);
        lastHost = host;
        lastResolvedHost = resolvedHost;
      }
      host = resolvedHost;
    }
  }

  const std::string server{host + ":" + port};

  try
  {
    disconnect();

    if (!conn)
    {
      conn = mysql_init(conn);
      if (!key.empty() || !cert.empty() || !ca.empty() || !capath.empty() || !ciphers.empty())
      {
        mysql_ssl_set(conn, key.empty() ? nullptr : key.c_str(),
                      cert.empty() ? nullptr : cert.c_str(), ca.empty() ? nullptr : ca.c_str(),
                      capath.empty() ? nullptr : capath.c_str(),
                      ciphers.empty() ? nullptr : ciphers.c_str());
      }
      mysql_options(conn, MYSQL_OPT_CONNECT_TIMEOUT, &connect_timeout);
    }

    // The database manager asks only once, at startup and when the profile is switched
    if (unreachableServers.IsPaused(server) && BlocksUserInterface() &&
        !CServiceBroker::GetDatabaseManager().IsConnecting())
    {
      CLog::LogF(LOGDEBUG, "{} didn't answer a moment ago, not connecting to it yet", server);
      return DB_CONNECTION_NONE;
    }

    if (!CWakeOnAccess::GetInstance().WakeUpHost(host, "MySQL : " + db))
      return DB_CONNECTION_NONE;

    const auto start = std::chrono::steady_clock::now();

    // establish connection with just user credentials
    if (mysql_real_connect(conn, host.c_str(), login.c_str(), passwd.c_str(), nullptr,
                           std::atoi(port.c_str()), nullptr,
                           compression ? CLIENT_COMPRESS : 0) != nullptr)
    {
      unreachableServers.Connected(server);
      if (BlocksUserInterface())
        DetectUnreachableServer(conn);

      static bool showed_ver_info = false;
      if (!showed_ver_info)
      {
        CLog::Log(LOGINFO, "MYSQL: client library {}", mysql_get_client_info());

        std::string versionString = mysql_get_server_info(conn);
        CLog::Log(LOGINFO, "MYSQL: Connected to version {}", versionString);
        showed_ver_info = true;

        // Undo MariaDB 10.x version string hack - remove the prefix
        if (versionString.starts_with(MARIADB_10_HACK_PREFIX))
          versionString = versionString.substr(MARIADB_10_HACK_PREFIX.size());

        const MySQLDbVersion version = VersionNumber(versionString);

        CLog::LogF(LOGDEBUG, "server version interpreted as {}.{}.{}", version.m_major,
                   version.m_minor, version.m_patch);

        const std::string_view minVersionString =
            versionString.find("MariaDB") != std::string::npos ? MIN_MARIADB_STR : MIN_MYSQL_STR;
        const MySQLDbVersion minVersion = VersionNumber(minVersionString);

        if (version < minVersion)
        {
          CLog::Log(LOGERROR,
                    "MYSQL: Your database server version {} is very old. Kodi requires at least "
                    "MySQL {} or MariaDB {}.",
                    versionString, MIN_MYSQL_STR, MIN_MARIADB_STR);

          throw DbErrors("database server version %s is too old", versionString.c_str());
        }
      }

      // disable mysql autocommit since we handle it
      //mysql_autocommit(conn, false);

      // enforce charset usage
      if (mysql_set_character_set(conn, DEF_CHARSET)) // returns 0 on success
      {
        CLog::Log(LOGERROR, "Unable to set {} charset: {} [{}]({})", DEF_CHARSET, db,
                  mysql_errno(conn), mysql_error(conn));
      }

      configure_connection();

      // check existence
      if (create_new && !exists())
      {
        const std::string sqlcmd{
            StringUtils::Format("CREATE DATABASE `{}` {}", db, SQL_CHARSET_COLLATION)};
        const int ret = query_with_reconnect(sqlcmd);
        if (ret != MYSQL_OK)
        {
          throw DbErrors("Can't create new database: '%s' (%d)", db.c_str(), ret);
        }
      }

      if (mysql_select_db(conn, db.c_str()) == 0)
      {
        active = true;
        return DB_CONNECTION_OK;
      }
    }

    // A server that refuses the connection does so at once, and can be asked again right away
    const unsigned int connectError = mysql_errno(conn);
    if ((connectError == CR_CONNECTION_ERROR || connectError == CR_CONN_HOST_ERROR ||
         connectError == CR_SERVER_LOST) &&
        std::chrono::steady_clock::now() - start > std::chrono::seconds(1))
      unreachableServers.TimedOut(server);

    // if we failed above, either credentials were incorrect or the database didn't exist
    if (mysql_errno(conn) == ER_BAD_DB_ERROR)
    {
      if (create_new && create() == MYSQL_OK)
      {
        active = true;
        return DB_CONNECTION_OK;
      }
      else
      {
        return DB_CONNECTION_DATABASE_NOT_FOUND; // we're connected, but database does not exist
      }
    }

    CLog::Log(LOGERROR, "Unable to open database: {} [{}]({})", db, mysql_errno(conn),
              mysql_error(conn));

    return DB_CONNECTION_NONE;
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Unable to open database: {} ({})", db, GetLastError());
  }
  return DB_CONNECTION_NONE;
}

void MysqlDatabase::disconnect()
{
  if (conn)
  {
    mysql_close(conn);
    conn = nullptr;
  }

  active = false;
}

int MysqlDatabase::create()
{
  return connect(true);
}

int MysqlDatabase::drop()
{
  if (!active)
    throw DbErrors("Can't drop database: no active connection...");

  const std::string sqlcmd{StringUtils::Format("DROP DATABASE `{}`", db)};
  const int ret = query_with_reconnect(sqlcmd);
  if (ret != MYSQL_OK)
    throw DbErrors("Can't drop database: '%s' (%d)", db.c_str(), ret);

  disconnect();
  return DB_COMMAND_OK;
}

int MysqlDatabase::copy(const char* backup_name)
{
  if (!active || !conn)
    throw DbErrors("Can't copy database: no active connection...");

  CLog::LogF(LOGDEBUG, "Copying from {} to {} at {}", db, backup_name, host);

  // ensure we're connected to the db we are about to copy
  int ret = mysql_select_db(conn, db.c_str());
  if (ret != MYSQL_OK)
    throw DbErrors("Can't connect to source database: '%s' (%d)", db.c_str(), ret);

  // grab a list of base tables only (no views)
  std::string sqlcmd{"SHOW FULL TABLES WHERE Table_type = 'BASE TABLE'"};
  ret = query_with_reconnect(sqlcmd);
  if (ret != MYSQL_OK)
    throw DbErrors("Can't determine base tables for copy (%d)", ret);

  // get list of all tables from old DB
  MYSQL_RES* res = mysql_store_result(conn);

  if (res)
  {
    if (mysql_num_rows(res) == 0)
    {
      mysql_free_result(res);
      throw DbErrors("The source database was unexpectedly empty.");
    }

    const std::string resolvedEngine = ResolveStorageEngine();

    // create the new database
    sqlcmd = StringUtils::Format("CREATE DATABASE `{}` {}", backup_name, SQL_CHARSET_COLLATION);
    ret = query_with_reconnect(sqlcmd);
    if (ret != MYSQL_OK)
    {
      mysql_free_result(res);
      throw DbErrors("Can't create database for copy: '%s' (%d)", db.c_str(), ret);
    }

    MYSQL_ROW row;

    // duplicate each table from old db to new db
    while ((row = mysql_fetch_row(res)) != nullptr)
    {
      if (!IsValidIdentifier(row[0]))
      {
        CLog::LogF(LOGERROR, "Invalid table name {} - skipped.", row[0]);
        continue;
      }

      // Copy the table definition
      sqlcmd = StringUtils::Format("CREATE TABLE `{}`.`{}` LIKE `{}`", backup_name, row[0], row[0]);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't copy schema for table '%s' (%d)", row[0], ret);
      }

      // every index is rebuilt after the copy, and one kept here slows each inserted row
      sqlcmd = StringUtils::Format(
          "SELECT DISTINCT index_name FROM information_schema.statistics WHERE table_schema = "
          "'{}' AND table_name = '{}' AND index_name != 'PRIMARY'",
          backup_name, row[0]);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't list the indexes of table '%s' (%d)", row[0], ret);
      }
      std::string dropIndexes;
      if (MYSQL_RES* indexes = mysql_store_result(conn))
      {
        while (const MYSQL_ROW index = mysql_fetch_row(indexes))
          dropIndexes +=
              StringUtils::Format("{}DROP INDEX `{}`", dropIndexes.empty() ? "" : ", ", index[0]);
        mysql_free_result(indexes);
      }
      if (!dropIndexes.empty())
      {
        sqlcmd = StringUtils::Format("ALTER TABLE `{}`.`{}` {}", backup_name, row[0], dropIndexes);
        ret = query_with_reconnect(sqlcmd);
        if (ret != MYSQL_OK)
        {
          mysql_free_result(res);
          throw DbErrors("Can't drop the indexes of table '%s' (%d)", row[0], ret);
        }
      }

      // The copy inherits the storage engine, alter it for safety before setting the character set
      if (!ChangeStorageEngine(backup_name, row[0], resolvedEngine))
      {
        mysql_free_result(res);
        throw DbErrors("Unable to change the storage engine of '%s'.'%s'", backup_name, row[0]);
      }

      // The copy inherits the charset and collation of the original.
      // Set the character set and collation of the table (including current and future columns)
      sqlcmd = StringUtils::Format("ALTER TABLE `{}`.{} CONVERT TO {}", backup_name, row[0],
                                   SQL_CHARSET_COLLATION);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't set character set and collation for table '%s' (%d)", row[0], ret);
      }

      // copy the table data
      sqlcmd = StringUtils::Format("INSERT INTO `{}`.`{}` SELECT * FROM `{}`", backup_name, row[0],
                                   row[0]);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't copy data for table '%s' (%d)", row[0], ret);
      }
    }
    mysql_free_result(res);

    // we don't recreate views, indices, or triggers on copy
    // as we'll be dropping and recreating them anyway
  }

  return 1;
}

int MysqlDatabase::drop_analytics()
{
  if (!active || !conn)
    throw DbErrors("Can't clean database: no active connection...");

  // ensure we're connected to the db we are about to clean from stuff
  int ret = mysql_select_db(conn, db.c_str());
  if (ret != MYSQL_OK)
    throw DbErrors("Can't connect to database: '%s' (%d)", db.c_str(), ret);

  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning indexes from database {} at {}", db, host);

  // getting a list of indexes in the database
  std::string sqlcmd{StringUtils::Format(
      "SELECT DISTINCT table_name, index_name FROM information_schema.statistics WHERE index_name "
      "!= 'PRIMARY' AND table_schema = '{}'",
      db)};
  ret = query_with_reconnect(sqlcmd);
  if (ret != MYSQL_OK)
    throw DbErrors("Can't determine list of indexes to drop (%d)", ret);

  // we will acquire lists here
  MYSQL_RES* res = mysql_store_result(conn);
  MYSQL_ROW row;

  if (res)
  {
    while ((row = mysql_fetch_row(res)) != nullptr)
    {
      sqlcmd = StringUtils::Format("ALTER TABLE `{}`.`{}` DROP INDEX `{}`", db, row[0], row[1]);
      ret = query_with_reconnect(sqlcmd);

      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't drop index '%s' (%d)", row[0], ret);
      }
    }
    mysql_free_result(res);
  }

  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning views from database {} at {}", db, host);

  // next topic is a views list
  sqlcmd = StringUtils::Format(
      "SELECT table_name FROM information_schema.views WHERE table_schema = '{}'", db);
  ret = query_with_reconnect(sqlcmd);
  if (ret != MYSQL_OK)
    throw DbErrors("Can't determine list of views to drop. (%d)", ret);

  res = mysql_store_result(conn);

  if (res)
  {
    while ((row = mysql_fetch_row(res)) != nullptr)
    {
      /* we do not need IF EXISTS because these views are exist */
      sqlcmd = StringUtils::Format("DROP VIEW `{}`.`{}`", db, row[0]);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't drop view '%s' (%d)", row[0], ret);
      }
    }
    mysql_free_result(res);
  }

  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning triggers from database {} at {}", db, host);

  // triggers
  sqlcmd = StringUtils::Format(
      "SELECT trigger_name FROM information_schema.triggers WHERE event_object_schema = '{}'", db);
  ret = query_with_reconnect(sqlcmd.c_str());
  if (ret != MYSQL_OK)
    throw DbErrors("Can't determine list of triggers to drop (%d)", ret);

  res = mysql_store_result(conn);

  if (res)
  {
    while ((row = mysql_fetch_row(res)) != nullptr)
    {
      sqlcmd = StringUtils::Format("DROP TRIGGER `{}`.`{}`", db, row[0]);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't drop trigger '%s' (%d)", row[0], ret);
      }
    }
    mysql_free_result(res);
  }

  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning functions from database {} at {}", db, host);

  // Native functions
  sqlcmd = StringUtils::Format("SELECT routine_name FROM information_schema.routines "
                               "WHERE routine_type = 'FUNCTION' and routine_schema = '{}'",
                               db);
  ret = query_with_reconnect(sqlcmd.c_str());
  if (ret != MYSQL_OK)
    throw DbErrors("Can't determine list of routines to drop (%d)", ret);

  res = mysql_store_result(conn);

  if (res)
  {
    while ((row = mysql_fetch_row(res)) != nullptr)
    {
      sqlcmd = StringUtils::Format("DROP FUNCTION `{}`.`{}`", db, row[0]);
      ret = query_with_reconnect(sqlcmd);
      if (ret != MYSQL_OK)
      {
        mysql_free_result(res);
        throw DbErrors("Can't drop function '%s' (%d)", row[0], ret);
      }
    }
    mysql_free_result(res);
  }

  return 1;
}

int MysqlDatabase::query_with_reconnect(std::string_view query)
{
  int attempts = 5;
  int result;

  // try to reconnect if server is gone
  while (((result = mysql_real_query(conn, query.data(), query.size())) != MYSQL_OK) &&
         ((result = mysql_errno(conn)) == CR_SERVER_GONE_ERROR || result == CR_SERVER_LOST) &&
         (attempts-- > 0))
  {
    // A transaction ends with its connection, the server rolling back what it wrote. The statement
    // isn't run again on a new connection, where it would be committed alone; the statement after
    // the transaction ends reconnects.
    if (_in_transaction)
    {
      CLog::Log(LOGERROR, "MYSQL server has gone during a transaction, which is rolled back.");
      _transaction_lost = true;
      return result;
    }

    CLog::Log(LOGINFO, "MYSQL server has gone. Will try {} more attempt(s) to reconnect.",
              attempts);
    active = false;
    // Each attempt can take the whole connect timeout. If the first gets no connection, the query
    // runs once more only to fail as it does without one.
    if (connect(true) == DB_CONNECTION_NONE && BlocksUserInterface())
      attempts = 0;
  }

  // The server rolls back the whole transaction of a statement that would have deadlocked. Of one
  // that waited too long for a lock, it rolls back the statement, or the whole transaction where
  // innodb_rollback_on_timeout is on: either way, the transaction can't be written whole.
  constexpr int LOCK_WAIT_TIMEOUT{1205}; // ER_LOCK_WAIT_TIMEOUT
  constexpr int LOCK_DEADLOCK{1213}; // ER_LOCK_DEADLOCK
  if (_in_transaction && (result == LOCK_DEADLOCK || result == LOCK_WAIT_TIMEOUT))
  {
    if (result == LOCK_DEADLOCK)
      CLog::Log(LOGERROR, "MYSQL rolled back the transaction to end a deadlock.");
    else
      CLog::Log(LOGERROR, "MYSQL timed out waiting for a lock, which fails the transaction.");
    _transaction_lost = true;
  }

  return result;
}

long MysqlDatabase::nextid(const char* sname)
{
  CLog::LogFC(LOGDEBUG, LOGDATABASE, "nextid for {}", sname);

  if (!active)
    return DB_UNEXPECTED_RESULT;

  const char* seq_table = "sys_seq";
  int id;
  std::string sqlcmd{
      StringUtils::Format("SELECT nextid FROM {} WHERE seq_name = '{}'", seq_table, sname)};
  int err = query_with_reconnect(sqlcmd);
  CLog::LogFC(LOGDEBUG, LOGDATABASE, "will request");
  if (err != 0)
  {
    return DB_UNEXPECTED_RESULT;
  }
  MYSQL_RES* res = mysql_store_result(conn);
  if (res)
  {
    if (mysql_num_rows(res) == 0)
    {
      id = 1;
      sqlcmd = StringUtils::Format("INSERT INTO {} (nextid,seq_name) VALUES ({},'{}')", seq_table,
                                   id, sname);
      mysql_free_result(res);
      err = query_with_reconnect(sqlcmd);
      if (err != 0)
        return DB_UNEXPECTED_RESULT;

      return id;
    }
    else
    {
      id = -1;
      sqlcmd = StringUtils::Format("UPDATE {} SET nextid=%d WHERE seq_name = '{}'", seq_table, id,
                                   sname);
      mysql_free_result(res);
      err = query_with_reconnect(sqlcmd);
      if (err != 0)
        return DB_UNEXPECTED_RESULT;

      return id;
    }
  }
  return DB_UNEXPECTED_RESULT;
}

// methods for transactions
// ---------------------------------------------
void MysqlDatabase::start_transaction()
{
  assert(!_in_transaction);
  if (_in_transaction)
  {
    CLog::LogF(LOGERROR, "error: nested transactions are not supported.");
    return;
  }

  // Run as any statement outside a transaction is, it connects again where the connection was lost,
  // as it is with a transaction lost with it
  constexpr const char* sql{"SET autocommit=0"};
  const int result{conn ? query_with_reconnect(sql) : CR_SERVER_GONE_ERROR};
  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Start transaction");

  // Begun or not, its caller writes in it and ends it. One that couldn't be begun takes nothing,
  // rather than have each statement committed alone, and fails its commit.
  _in_transaction = true;
  _transaction_lost = result != MYSQL_OK;
  if (_transaction_lost)
  {
    if (!conn)
      throw DbErrors("No Database Connection");
    setErr(result, sql);
    throw DbErrors("%s", getErrorMsg());
  }
}

void MysqlDatabase::commit_transaction()
{
  assert(_in_transaction);
  if (!_in_transaction)
    return;

  const bool lost{_transaction_lost};
  const bool committed{!lost && mysql_commit(conn) == 0};
  std::string error;
  if (!committed)
  {
    if (lost)
      error =
          StringUtils::Format("[{}] The transaction can't be committed, as it was rolled back", db);
    else
    {
      const int result{static_cast<int>(mysql_errno(conn))};
      setErr(result, "COMMIT");
      error = getErrorMsg();
      // Lost before the server answered, the commit may have been made
      if (result == CR_SERVER_GONE_ERROR || result == CR_SERVER_LOST)
        CLog::Log(LOGERROR, "MYSQL server has gone during a commit, which may have been made.");
    }
    // Nothing more of it is committed
    if (active)
      mysql_rollback(conn);
  }
  if (active)
    mysql_autocommit(conn, true);
  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Commit transaction");
  _in_transaction = false;
  _transaction_lost = false;
  if (!committed)
    throw DbErrors("%s", error.c_str());
}

void MysqlDatabase::rollback_transaction()
{
  // A commit that failed has ended its transaction already
  if (!_in_transaction)
    return;

  if (active)
  {
    mysql_rollback(conn);
    mysql_autocommit(conn, true);
  }
  CLog::LogFC(LOGDEBUG, LOGDATABASE, "Rollback transaction");
  _in_transaction = false;
  _transaction_lost = false;
}

bool MysqlDatabase::exists()
{
  bool ret = false;

  if (!conn || mysql_ping(conn))
  {
    CLog::Log(LOGERROR, "Not connected to database, test of existence is not possible.");
    return ret;
  }

  MYSQL_RES* result = mysql_list_dbs(conn, db.c_str());
  if (!result)
  {
    CLog::Log(LOGERROR, "Database is not present, does the user has CREATE DATABASE permission");
    return false;
  }

  ret = (mysql_num_rows(result) > 0);
  mysql_free_result(result);

  // Check if there is some tables ( to permit user with no create database rights
  if (ret)
  {
    result = mysql_list_tables(conn, nullptr);
    if (result)
      ret = (mysql_num_rows(result) > 0);

    mysql_free_result(result);
  }

  return ret;
}

// methods for formatting
// ---------------------------------------------
std::string MysqlDatabase::vprepare(std::string_view format, va_list args)
{
  std::string strFormat{format};
  //  Transform the %s printf format specifier to the Sqlite specific %q for sql-safe escape of
  //  quotes in format parameters. mysql_vmprintf() is derived from sqlite3.c and understands it
  //  the same way.
  EscapeStringConversions(strFormat);

  std::string strResult = mysql_vmprintf(strFormat.c_str(), args);
  //  RAND() is the mysql form of RANDOM()
  size_t pos = 0;
  while ((pos = strResult.find("RANDOM()", pos)) != std::string::npos)
  {
    strResult.replace(pos, 8, "RAND()");
    pos += 7;
  }

  // Translation of the builtin Sqlite function strftime("%s",x)
  //
  // strftime("%s",x) returns seconds since 1970-01-01 (Unix epoch) as text.
  // The MySQL equivalent, UNIX_TIMESTAMP(x), returns fractional seconds since Unix epoch as decimal.
  //
  // The translation supports only the case of a result cast to INTEGER / SIGNED INTEGER, which
  // yields the same outcome for Sqlite and MySQL: integer seconds since Unix epoch.
  //
  //! @todo int overflow issue of UNIX_TIMESTAMP to be solved by 2038 for 32 bit MySQL systems
  static std::string_view strfTimeString = "CAST(strftime(\"%s\",";
  static std::string_view unixTimestampString = "CAST(UNIX_TIMESTAMP(";
  pos = 0;
  while ((pos = strResult.find(strfTimeString, pos)) != std::string::npos)
  {
    // Tested before CAST statements translation - Sqlite syntax is expected.
    static std::string_view asString = " AS INTEGER";
    std::size_t pos2 = strResult.find(asString, pos + strfTimeString.size());

    if (pos2 != std::string::npos)
    {
      strResult.replace(pos, strfTimeString.size(), unixTimestampString);
      pos = pos2 + asString.size();
    }
    else
    {
      // Other casts of strftime("%s",xx) are not handled
      CLog::LogF(
          LOGERROR,
          "Conversion of strftime(\"%s\", xxx) to a type other than INTEGER is not supported.");
      CLog::LogF(LOGERROR, "{}", strResult);

      pos += strfTimeString.size();
    }
  }

  // Replace some dataypes in CAST statements:
  // before: CAST(iFoo AS TEXT), CAST(foo AS INTEGER)
  // after:  CAST(iFoo AS CHAR), CAST(foo AS SIGNED INTEGER)
  pos = strResult.find("CAST(");
  while (pos != std::string::npos)
  {
    size_t pos2 = strResult.find(" AS TEXT)", pos + 1);
    if (pos2 != std::string::npos)
      strResult.replace(pos2, 9, " AS CHAR)");
    else
    {
      pos2 = strResult.find(" AS INTEGER)", pos + 1);
      if (pos2 != std::string::npos)
        strResult.replace(pos2, 12, " AS SIGNED INTEGER)");
    }
    pos = strResult.find("CAST(", pos + 1);
  }

  // Remove COLLATE NOCASE the SQLite case insensitive collation.
  // In MySQL all tables are defined with case insensitive collation utf8mb4_general_ci
  pos = 0;
  static std::string_view collateNoCase = " COLLATE NOCASE";
  while ((pos = strResult.find(collateNoCase, pos)) != std::string::npos)
  {
    strResult.erase(pos, collateNoCase.size());
    pos++;
  }

  // Remove COLLATE ALPHANUM the SQLite custom collation.
  pos = 0;
  static std::string_view collateAlphanum = " COLLATE ALPHANUM";
  while ((pos = strResult.find(collateAlphanum, pos)) != std::string::npos)
  {
    strResult.erase(pos, collateAlphanum.size());
    pos++;
  }

  return strResult;
}

namespace
{
/* vsprintf() functionality is based on sqlite3.c functions */

/*
 ** Conversion types fall into various categories as defined by the
 ** following enumeration.
 */
constexpr uint8_t etRADIX = 1; /* Integer types.  %d, %x, %o, and so forth */
constexpr uint8_t etFLOAT = 2; /* Floating point.  %f */
constexpr uint8_t etEXP = 3; /* Exponential notation. %e and %E */
constexpr uint8_t etGENERIC = 4; /* Floating or exponential, depending on exponent. %g */
constexpr uint8_t etSIZE = 5; /* Return number of characters processed so far. %n */
constexpr uint8_t etSTRING = 6; /* Strings. %s */
constexpr uint8_t etDYNSTRING = 7; /* Dynamically allocated strings. %z */
constexpr uint8_t etPERCENT = 8; /* Percent symbol. %% */
constexpr uint8_t etCHARX = 9; /* Characters. %c */
/* The rest are extensions, not normally found in printf() */
constexpr uint8_t etSQLESCAPE = 10; /* Strings with '\'' doubled. Strings with '\\' escaped.  %q */
constexpr uint8_t etSQLESCAPE2 =
    11; /* Strings with '\'' doubled and enclosed in '', NULL pointers replaced by SQL NULL.  %Q */
constexpr uint8_t etPOINTER = 14; /* The %p conversion */
constexpr uint8_t etSQLESCAPE3 = 15; /* %w -> Strings with '\"' doubled */

constexpr uint8_t etINVALID = 0; /* Any unrecognized conversion type */

/*
 ** Each builtin conversion character (ex: the 'd' in "%d") is described
 ** by an instance of the following structure
 */
struct et_info
{ /* Information about each format field */
  char fmttype; /* The format field code letter */
  uint8_t base; /* The base for radix conversion */
  uint8_t flags; /* One or more of FLAG_ constants below */
  uint8_t type; /* Conversion paradigm */
  uint8_t charset; /* Offset into aDigits[] of the digits string */
  uint8_t prefix; /* Offset into aPrefix[] of the prefix string */
};

/*
 ** Allowed values for et_info.flags
 */
constexpr uint8_t FLAG_SIGNED = 1; /* True if the value to convert is signed */
constexpr uint8_t FLAG_INTERN = 2; /* True if for internal use only */
constexpr uint8_t FLAG_STRING = 4; /* Allow infinity precision */

/*
 ** The following table is searched linearly, so it is good to put the
 ** most frequently used conversion types first.
 */
const char aDigits[] = "0123456789ABCDEF0123456789abcdef";
const char aPrefix[] = "-x0\000X0";

// clang-format off
constexpr std::array<et_info, 20> fmtinfo = {{
  {'d', 10, 1, etRADIX,      0,  0},
  {'s', 0,  4, etSTRING,     0,  0},
  {'g', 0,  1, etGENERIC,    30, 0},
  {'z', 0,  4, etDYNSTRING,  0,  0},
  {'q', 0,  4, etSQLESCAPE,  0,  0},
  {'Q', 0,  4, etSQLESCAPE2, 0,  0},
  {'w', 0,  4, etSQLESCAPE3, 0,  0},
  {'c', 0,  0, etCHARX,      0,  0},
  {'o', 8,  0, etRADIX,      0,  2},
  {'u', 10, 0, etRADIX,      0,  0},
  {'x', 16, 0, etRADIX,      16, 1},
  {'X', 16, 0, etRADIX,      0,  4},
  {'f', 0,  1, etFLOAT,      0,  0},
  {'e', 0,  1, etEXP,        30, 0},
  {'E', 0,  1, etEXP,        14, 0},
  {'G', 0,  1, etGENERIC,    14, 0},
  {'i', 10, 1, etRADIX,      0,  0},
  {'n', 0,  0, etSIZE,       0,  0},
  {'%', 0,  0, etPERCENT,    0,  0},
  {'p', 16, 0, etPOINTER,    0,  1},
}};
// clang-format on

#ifndef MYSQL_PRINT_BUF_SIZE
#define MYSQL_PRINT_BUF_SIZE 350
#endif

constexpr int etBUFSIZE = MYSQL_PRINT_BUF_SIZE; /* Size of the output buffer */

/*
 ** The maximum length of a TEXT or BLOB in bytes.   This also
 ** limits the size of a row in a table or index.
 **
 ** The hard limit is the ability of a 32-bit signed integer
 ** to count the size: 2^31-1 or 2147483647.
 */
#ifndef MYSQL_MAX_LENGTH
#define MYSQL_MAX_LENGTH 1000000000
#endif

/*
 ** An objected used to accumulate the text of a string where we
 ** do not necessarily know how big the string will be in the end.
 */
class CStrAccum
{
public:
  CStrAccum(char* zBase, int nAlloc, int maxAlloc)
    : m_zBase(zBase), m_zText(zBase), m_nAlloc(nAlloc), m_maxAlloc(maxAlloc)
  {
  }

  ~CStrAccum() { Reset(); }

  void VXPrintf(MYSQL* conn,
                const char* fmt, /* Format string */
                va_list ap /* arguments */);

  /*
   ** Finish off a string by making sure it is zero-terminated.
   ** Return a pointer to the resulting string.  Return a NULL
   ** pointer if any kind of error was encountered.
   */
  char* Finish()
  {
    if (m_zText)
    {
      m_zText[m_nChar] = 0;
      if (m_zText == m_zBase)
      {
        m_zText = static_cast<char*>(malloc(m_nChar + 1));
        if (m_zText)
        {
          memcpy(m_zText, m_zBase, m_nChar + 1);
        }
        else
        {
          m_mallocFailed = true;
        }
      }
    }
    return m_zText;
  }

private:
  /*
   ** Reset. Reclaim all malloced memory.
   */
  void Reset()
  {
    if (m_zText != m_zBase)
      free(m_zText);

    m_zText = nullptr;
  }

  /*
   ** Append n bytes of text from z to the string buffer.
   */
  bool Append(const char* z, int n);

  /*
   ** Append n space characters to the string buffer.
   */
  void AppendSpace(int n)
  {
    static const char zSpaces[] = "                             ";
    while (n >= static_cast<int>(sizeof(zSpaces) - 1))
    {
      Append(zSpaces, sizeof(zSpaces) - 1);
      n -= sizeof(zSpaces) - 1;
    }
    if (n > 0)
    {
      Append(zSpaces, n);
    }
  }

  /*
   ** "*val" is a double such that 0.1 <= *val < 10.0
   ** Return the ascii code for the leading digit of *val, then
   ** multiply "*val" by 10.0 to renormalize.
   **
   ** Example:
   **     input:     *val = 3.14159
   **     output:    *val = 1.4159    function return = '3'
   **
   ** The counter *cnt is incremented each time.  After counter exceeds
   ** 16 (the number of significant digits in a 64-bit float) '0' is
   ** always returned.
   */
  static char et_getdigit(double* val, int* cnt)
  {
    if ((*cnt)++ >= 16)
      return '0';

    auto digit = static_cast<int>(*val);
    double d = digit;
    digit += '0';
    *val = (*val - d) * 10.0;
    return static_cast<char>(digit);
  }

  char* m_zBase{nullptr}; /* A base allocation.  Not from malloc. */
  char* m_zText{nullptr}; /* The string collected so far */
  int m_nChar{0}; /* Length of the string so far */
  int m_nAlloc{0}; /* Amount of space allocated in zText */
  int m_maxAlloc{0}; /* Maximum allowed string length */
  bool m_mallocFailed{false}; /* Becomes true if any memory allocation fails */
  bool m_tooBig{false}; /* Becomes true if string size exceeds limits */
};

void CStrAccum::VXPrintf(MYSQL* conn,
                         const char* fmt, /* Format string */
                         va_list ap /* arguments */
)
{
  int c; /* Next character in the format string */
  char* bufpt; /* Pointer to the conversion buffer */
  int precision; /* Precision of the current field */
  int length; /* Length of the field */
  int idx; /* A general purpose loop counter */
  int width; /* Width of the current field */
  bool flag_leftjustify; /* True if "-" flag is present */
  bool flag_plussign; /* True if "+" flag is present */
  bool flag_blanksign; /* True if " " flag is present */
  bool flag_alternateform; /* True if "#" flag is present */
  bool flag_altform2; /* True if "!" flag is present */
  bool flag_zeropad; /* True if field width constant starts with zero */
  bool flag_long; /* True if "l" flag is present */
  bool flag_longlong; /* True if the "ll" flag is present */
  bool done; /* Loop termination flag */
  uint64_t longvalue; /* Value for integer types */
  double realvalue; /* Value for real types */
  const et_info* infop; /* Pointer to the appropriate info structure */
  char buf[etBUFSIZE]; /* Conversion buffer */
  char prefix; /* Prefix character.  "+" or "-" or " " or '\0'. */
  uint8_t xtype = 0; /* Conversion paradigm */
  char* zExtra; /* Extra memory used for etTCLESCAPE conversions */
  int exp;
  int e2; /* exponent of real numbers */
  double rounder; /* Used for rounding floating point values */
  bool flag_dp; /* True if decimal point should be shown */
  bool flag_rtz; /* True if trailing zeros should be removed */
  bool flag_exp; /* True to force display of the exponent */
  int nsd; /* Number of significant digits returned */

  length = 0;
  bufpt = 0;
  for (; (c = (*fmt)) != 0; ++fmt)
  {
    bool isLike = false;
    if (c != '%')
    {
      int amt;
      bufpt = const_cast<char*>(fmt);
      amt = 1;
      while ((c = (*++fmt)) != '%' && c != 0)
        amt++;
      isLike = Append(bufpt, amt);
      if (c == 0)
        break;
    }
    if ((c = (*++fmt)) == 0)
    {
      Append("%", 1);
      break;
    }
    /* Find out what flags are present */
    flag_leftjustify = flag_plussign = flag_blanksign = flag_alternateform = flag_altform2 =
        flag_zeropad = false;
    done = false;
    do
    {
      switch (c)
      {
        case '-':
          flag_leftjustify = true;
          break;
        case '+':
          flag_plussign = true;
          break;
        case ' ':
          flag_blanksign = true;
          break;
        case '#':
          flag_alternateform = true;
          break;
        case '!':
          flag_altform2 = true;
          break;
        case '0':
          flag_zeropad = true;
          break;
        default:
          done = true;
          break;
      }
    } while (!done && (c = (*++fmt)) != 0);
    /* Get the field width */
    width = 0;
    if (c == '*')
    {
      width = va_arg(ap, int);
      if (width < 0)
      {
        flag_leftjustify = true;
        width = -width;
      }
      c = *++fmt;
    }
    else
    {
      while (c >= '0' && c <= '9')
      {
        width = width * 10 + c - '0';
        c = *++fmt;
      }
    }
    if (width > etBUFSIZE - 10)
    {
      width = etBUFSIZE - 10;
    }
    /* Get the precision */
    if (c == '.')
    {
      precision = 0;
      c = *++fmt;
      if (c == '*')
      {
        precision = va_arg(ap, int);
        if (precision < 0)
          precision = -precision;
        c = *++fmt;
      }
      else
      {
        while (c >= '0' && c <= '9')
        {
          precision = precision * 10 + c - '0';
          c = *++fmt;
        }
      }
    }
    else
    {
      precision = -1;
    }
    /* Get the conversion type modifier */
    if (c == 'l')
    {
      flag_long = true;
      c = *++fmt;
      if (c == 'l')
      {
        flag_longlong = true;
        c = *++fmt;
      }
      else
      {
        flag_longlong = false;
      }
    }
    else
    {
      flag_long = flag_longlong = false;
    }
    /* Fetch the info entry for the field */
    infop = fmtinfo.data();
    xtype = etINVALID;

    for (const auto& info : fmtinfo)
    {
      if (c != info.fmttype)
        continue;

      infop = &info;

      if ((infop->flags & FLAG_INTERN) == 0)
      {
        xtype = infop->type;
      }
      else
      {
        return;
      }

      break;
    }

    zExtra = nullptr;

    /* Limit the precision to prevent overflowing buf[] during conversion */
    if (precision > etBUFSIZE - 40 && (infop->flags & FLAG_STRING) == 0)
    {
      precision = etBUFSIZE - 40;
    }

    /*
    ** At this point, variables are initialized as follows:
    **
    **   flag_alternateform          TRUE if a '#' is present.
    **   flag_altform2               TRUE if a '!' is present.
    **   flag_plussign               TRUE if a '+' is present.
    **   flag_leftjustify            TRUE if a '-' is present or if the
    **                               field width was negative.
    **   flag_zeropad                TRUE if the width began with 0.
    **   flag_long                   TRUE if the letter 'l' (ell) prefixed
    **                               the conversion character.
    **   flag_longlong               TRUE if the letter 'll' (ell ell) prefixed
    **                               the conversion character.
    **   flag_blanksign              TRUE if a ' ' is present.
    **   width                       The specified field width.  This is
    **                               always non-negative.  Zero is the default.
    **   precision                   The specified precision.  The default
    **                               is -1.
    **   xtype                       The class of the conversion.
    **   infop                       Pointer to the appropriate info struct.
    */
    switch (xtype)
    {
      case etPOINTER:
        flag_longlong = sizeof(char*) == sizeof(int64_t);
        flag_long = sizeof(char*) == sizeof(long int);
        /* Fall through into the next case */
        [[fallthrough]];
      case etRADIX:
        if (infop->flags & FLAG_SIGNED)
        {
          int64_t v;
          if (flag_longlong)
          {
            v = va_arg(ap, int64_t);
          }
          else if (flag_long)
          {
            v = va_arg(ap, long int);
          }
          else
          {
            v = va_arg(ap, int);
          }
          if (v < 0)
          {
            longvalue = -v;
            prefix = '-';
          }
          else
          {
            longvalue = v;
            if (flag_plussign)
              prefix = '+';
            else if (flag_blanksign)
              prefix = ' ';
            else
              prefix = 0;
          }
        }
        else
        {
          if (flag_longlong)
          {
            longvalue = va_arg(ap, uint64_t);
          }
          else if (flag_long)
          {
            longvalue = va_arg(ap, unsigned long int);
          }
          else
          {
            longvalue = va_arg(ap, unsigned int);
          }
          prefix = 0;
        }
        if (longvalue == 0)
          flag_alternateform = false;
        if (flag_zeropad && precision < width - (prefix != 0))
        {
          precision = width - (prefix != 0);
        }
        bufpt = &buf[etBUFSIZE - 1];
        {
          const char* cset;
          int base;
          cset = &aDigits[infop->charset];
          base = infop->base;
          do
          { /* Convert to ascii */
            *(--bufpt) = cset[longvalue % base];
            longvalue = longvalue / base;
          } while (longvalue > 0);
        }
        length = (int)(&buf[etBUFSIZE - 1] - bufpt);
        for (idx = precision - length; idx > 0; idx--)
        {
          *(--bufpt) = '0'; /* Zero pad */
        }
        if (prefix)
          *(--bufpt) = prefix; /* Add sign */
        if (flag_alternateform && infop->prefix)
        { /* Add "0" or "0x" */
          const char* pre;
          char x;
          pre = &aPrefix[infop->prefix];
          for (; (x = (*pre)) != 0; pre++)
            *(--bufpt) = x;
        }
        length = (int)(&buf[etBUFSIZE - 1] - bufpt);
        bufpt[length] = 0;
        break;
      case etFLOAT:
      case etEXP:
      case etGENERIC:
        realvalue = va_arg(ap, double);
        if (precision < 0)
          precision = 6; /* Set default precision */
        if (precision > etBUFSIZE / 2 - 10)
          precision = etBUFSIZE / 2 - 10;
        if (realvalue < 0.0)
        {
          realvalue = -realvalue;
          prefix = '-';
        }
        else
        {
          if (flag_plussign)
            prefix = '+';
          else if (flag_blanksign)
            prefix = ' ';
          else
            prefix = 0;
        }
        if (xtype == etGENERIC && precision > 0)
          precision--;
        /* It makes more sense to use 0.5 */
        for (idx = precision, rounder = 0.5; idx > 0; idx--, rounder *= 0.1)
        {
        }
        if (xtype == etFLOAT)
          realvalue += rounder;
        /* Normalize realvalue to within 10.0 > realvalue >= 1.0 */
        exp = 0;
#if 0
        if( mysqlIsNaN((double)realvalue) ){
          bufpt = "NaN";
          length = 3;
          break;
        }
#endif
        if (realvalue > 0.0)
        {
          while (realvalue >= 1e32 && exp <= 350)
          {
            realvalue *= 1e-32;
            exp += 32;
          }
          while (realvalue >= 1e8 && exp <= 350)
          {
            realvalue *= 1e-8;
            exp += 8;
          }
          while (realvalue >= 10.0 && exp <= 350)
          {
            realvalue *= 0.1;
            exp++;
          }
          while (realvalue < 1e-8)
          {
            realvalue *= 1e8;
            exp -= 8;
          }
          while (realvalue < 1.0)
          {
            realvalue *= 10.0;
            exp--;
          }
          if (exp > 350)
          {
            if (prefix == '-')
            {
              bufpt = const_cast<char*>("-Inf");
            }
            else if (prefix == '+')
            {
              bufpt = const_cast<char*>("+Inf");
            }
            else
            {
              bufpt = const_cast<char*>("Inf");
            }
            length = static_cast<int>(strlen(bufpt));
            break;
          }
        }
        bufpt = buf;
        /*
        ** If the field type is etGENERIC, then convert to either etEXP
        ** or etFLOAT, as appropriate.
        */
        flag_exp = xtype == etEXP;
        if (xtype != etFLOAT)
        {
          realvalue += rounder;
          if (realvalue >= 10.0)
          {
            realvalue *= 0.1;
            exp++;
          }
        }
        if (xtype == etGENERIC)
        {
          flag_rtz = !flag_alternateform;
          if (exp < -4 || exp > precision)
          {
            xtype = etEXP;
          }
          else
          {
            precision = precision - exp;
            xtype = etFLOAT;
          }
        }
        else
        {
          flag_rtz = false;
        }
        if (xtype == etEXP)
        {
          e2 = 0;
        }
        else
        {
          e2 = exp;
        }
        nsd = 0;
        flag_dp = (precision > 0 ? 1 : 0) || flag_alternateform || flag_altform2;
        /* The sign in front of the number */
        if (prefix)
        {
          *(bufpt++) = prefix;
        }
        /* Digits prior to the decimal point */
        if (e2 < 0)
        {
          *(bufpt++) = '0';
        }
        else
        {
          for (; e2 >= 0; e2--)
          {
            *(bufpt++) = et_getdigit(&realvalue, &nsd);
          }
        }
        /* The decimal point */
        if (flag_dp)
        {
          *(bufpt++) = '.';
        }
        /* "0" digits after the decimal point but before the first
        ** significant digit of the number */
        for (e2++; e2 < 0; precision--, e2++)
        {
          *(bufpt++) = '0';
        }
        /* Significant digits after the decimal point */
        while ((precision--) > 0)
        {
          *(bufpt++) = et_getdigit(&realvalue, &nsd);
        }
        /* Remove trailing zeros and the "." if no digits follow the "." */
        if (flag_rtz && flag_dp)
        {
          while (bufpt[-1] == '0')
            *(--bufpt) = 0;

          if (bufpt[-1] == '.')
          {
            if (flag_altform2)
            {
              *(bufpt++) = '0';
            }
            else
            {
              *(--bufpt) = 0;
            }
          }
        }
        /* Add the "eNNN" suffix */
        if (flag_exp || xtype == etEXP)
        {
          *(bufpt++) = aDigits[infop->charset];
          if (exp < 0)
          {
            *(bufpt++) = '-';
            exp = -exp;
          }
          else
          {
            *(bufpt++) = '+';
          }
          if (exp >= 100)
          {
            *(bufpt++) = (char)((exp / 100) + '0'); /* 100's digit */
            exp %= 100;
          }
          *(bufpt++) = (char)(exp / 10 + '0'); /* 10's digit */
          *(bufpt++) = (char)(exp % 10 + '0'); /* 1's digit */
        }
        *bufpt = 0;

        /* The converted number is in buf[] and zero terminated. Output it.
        ** Note that the number is in the usual order, not reversed as with
        ** integer conversions. */
        length = (int)(bufpt - buf);
        bufpt = buf;

        /* Special case:  Add leading zeros if the flag_zeropad flag is
        ** set and we are not left justified */
        if (flag_zeropad && !flag_leftjustify && length < width)
        {
          int i;
          int nPad = width - length;
          for (i = width; i >= nPad; i--)
          {
            bufpt[i] = bufpt[i - nPad];
          }
          i = prefix != 0;
          while (nPad--)
            bufpt[i++] = '0';
          length = width;
        }
        break;
      case etSIZE:
        *(va_arg(ap, int*)) = m_nChar;
        length = width = 0;
        break;
      case etPERCENT:
        buf[0] = '%';
        bufpt = buf;
        length = 1;
        break;
      case etCHARX:
        c = va_arg(ap, int);
        buf[0] = (char)c;
        if (precision >= 0)
        {
          for (idx = 1; idx < precision; idx++)
            buf[idx] = (char)c;
          length = precision;
        }
        else
        {
          length = 1;
        }
        bufpt = buf;
        break;
      case etSTRING:
      case etDYNSTRING:
        bufpt = va_arg(ap, char*);
        if (bufpt == 0)
        {
          bufpt = const_cast<char*>("");
        }
        else if (xtype == etDYNSTRING)
        {
          zExtra = bufpt;
        }
        if (precision >= 0)
        {
          for (length = 0; length < precision && bufpt[length]; length++)
          {
          }
        }
        else
        {
          length = static_cast<int>(strlen(bufpt));
        }
        break;
      case etSQLESCAPE:
      case etSQLESCAPE2:
      case etSQLESCAPE3:
      {
        int i;
        int j;
        int k;
        int n;
        int isnull;
        int needQuote;
        char ch;
        char q = ((xtype == etSQLESCAPE3) ? '"' : '\''); /* Quote character */
        std::string arg = va_arg(ap, char*);
        if (isLike)
          StringUtils::Replace(arg, "\\", "\\\\");
        const char* escarg = arg.c_str();

        isnull = escarg == 0;
        if (isnull)
          escarg = (xtype == etSQLESCAPE2 ? "NULL" : "(NULL)");
        k = precision;
        for (i = 0; k != 0 && (ch = escarg[i]) != 0; i++, k--)
          ;
        needQuote = !isnull && xtype == etSQLESCAPE2;
        n = i * 2 + 1 + needQuote * 2;
        if (n > etBUFSIZE)
        {
          bufpt = zExtra = (char*)malloc(n);
          if (bufpt == 0)
          {
            m_mallocFailed = true;
            return;
          }
        }
        else
        {
          bufpt = buf;
        }
        j = 0;
        if (needQuote)
          bufpt[j++] = q;
        k = i;
        j += mysql_real_escape_string(conn, bufpt, escarg, k);
        if (needQuote)
          bufpt[j++] = q;
        bufpt[j] = 0;
        length = j;
        /* The precision in %q and %Q means how many input characters to
        ** consume, not the length of the output...
        ** if( precision>=0 && precision<length ) length = precision; */
        break;
      }
      default:
      {
        return;
      }
    } /* End switch over the format type */
    /*
    ** The text of the conversion is pointed to by "bufpt" and is
    ** "length" characters long.  The field width is "width".  Do
    ** the output.
    */
    if (!flag_leftjustify)
    {
      int nspace;
      nspace = width - length;
      if (nspace > 0)
      {
        AppendSpace(nspace);
      }
    }
    if (length > 0)
    {
      Append(bufpt, length);
    }
    if (flag_leftjustify)
    {
      int nspace;
      nspace = width - length;
      if (nspace > 0)
      {
        AppendSpace(nspace);
      }
    }
    if (zExtra)
    {
      free(zExtra);
    }
  } /* End for loop over the format string */
} /* End of function */

bool CStrAccum::Append(const char* z, int n)
{
  if (m_tooBig || m_mallocFailed)
  {
    return false;
  }
  if (n < 0)
  {
    n = static_cast<int>(strlen(z));
  }
  if (n == 0 || z == nullptr)
  {
    return false;
  }
  if (m_nChar + n >= m_nAlloc)
  {
    char* zNew;
    int szNew = m_nChar;
    szNew += n + 1;
    if (szNew > m_maxAlloc)
    {
      Reset();
      m_tooBig = true;
      return false;
    }
    else
    {
      m_nAlloc = szNew;
    }
    zNew = static_cast<char*>(malloc(m_nAlloc));
    if (zNew)
    {
      memcpy(zNew, m_zText, m_nChar);
      Reset();
      m_zText = zNew;
    }
    else
    {
      m_mallocFailed = true;
      Reset();
      return false;
    }
  }

  bool isLike = false;
  std::string testString(z, n);
  if (testString.find("LIKE") != std::string::npos || testString.find("like") != std::string::npos)
  {
    CLog::Log(LOGDEBUG,
              "This query part contains a like, we will double backslash in the next field: {}",
              testString);
    isLike = true;
  }

  memcpy(&m_zText[m_nChar], z, n);
  m_nChar += n;
  return isLike;
}

size_t ci_find(std::string_view where, std::string_view what)
{
  const auto found = std::ranges::search(where, what, [](char l, char r)
                                         { return std::tolower(l) == std::tolower(r); });
  if (found.empty())
    return std::string::npos;
  else
    return std::distance(where.cbegin(), found.begin());
}

} // unnamed namespace

//************* MysqlDataset implementation ***************

/*
** Print into memory obtained from mysql_malloc().  Omit the internal
** %-conversion extensions.
*/
std::string MysqlDatabase::mysql_vmprintf(const char* zFormat, va_list ap)
{
  char zBase[MYSQL_PRINT_BUF_SIZE];
  CStrAccum acc{zBase, sizeof(zBase), MYSQL_MAX_LENGTH};
  acc.VXPrintf(conn, zFormat, ap);
  return acc.Finish();
}

MysqlDataset::~MysqlDataset() = default;

void MysqlDataset::set_autorefresh(bool val)
{
  autorefresh = val;
}

//--------- protected functions implementation -----------------//

MYSQL* MysqlDataset::handle()
{
  if (db)
  {
    return static_cast<MysqlDatabase*>(db)->getHandle();
  }

  return nullptr;
}

void MysqlDataset::make_query(StringList& _sql)
{
  std::string query;
  if (!db)
    throw DbErrors("No Database Connection");
  if (static_cast<MysqlDatabase*>(db)->transaction_lost())
    throw DbErrors("Can't write in a transaction that was rolled back");
  try
  {
    if (autocommit)
      db->start_transaction();

    for (const std::string& i : _sql)
    {
      query = i;
      Dataset::parse_sql(query);
      if ((static_cast<MysqlDatabase*>(db)->query_with_reconnect(query)) != MYSQL_OK)
      {
        throw DbErrors("%s", db->getErrorMsg());
      }
    } // end of for

    if (db->in_transaction() && autocommit)
      db->commit_transaction();

    active = true;
    ds_state = dsSelect;
    if (autorefresh)
      refresh();
  } // end of try
  catch (...)
  {
    if (db->in_transaction())
      db->rollback_transaction();
    throw;
  }
}

void MysqlDataset::make_insert()
{
  make_query(insert_sql);
  last();
}

void MysqlDataset::make_edit()
{
  make_query(update_sql);
}

void MysqlDataset::make_deletion()
{
  make_query(delete_sql);
}

void MysqlDataset::fill_fields()
{
  if (!db || (result.record_header.empty()) ||
      (result.records.size() < static_cast<unsigned int>(frecno)))
    return;

  if (fields_object->empty()) // Filling columns name
  {
    const size_t ncols = result.record_header.size();
    fields_object->resize(ncols);
    for (size_t i = 0; i < ncols; ++i)
    {
      (*fields_object)[i].props = result.record_header[i];
      std::string name = result.record_header[i].name;
      StringUtils::ToLower(name);
      name2indexMap.try_emplace(std::move(name), static_cast<unsigned int>(i));
    }
  }

  //Filling result
  if (!result.records.empty())
  {
    const sql_record* row = result.records[frecno];
    if (row)
    {
      const size_t ncols = row->size();
      fields_object->resize(ncols);
      for (size_t i = 0; i < ncols; ++i)
        (*fields_object)[i].val = row->at(i);
      return;
    }
  }
  const size_t ncols = result.record_header.size();
  fields_object->resize(ncols);
  for (size_t i = 0; i < ncols; ++i)
    (*fields_object)[i].val = "";
}

//------------- public functions implementation -----------------//
bool MysqlDataset::dropIndex(const char* table, const char* index)
{
  std::string sql;
  std::string sql_prepared;

  sql = "SELECT * FROM information_schema.statistics WHERE TABLE_SCHEMA=DATABASE() AND "
        "table_name='%s' AND index_name='%s'";
  sql_prepared = static_cast<MysqlDatabase*>(db)->prepare(sql.c_str(), table, index);

  if (!query(sql_prepared))
    return false;

  if (num_rows())
  {
    sql = "ALTER TABLE `%s` DROP INDEX `%s`";
    sql_prepared = static_cast<MysqlDatabase*>(db)->prepare(sql.c_str(), table, index);

    if (exec(sql_prepared) != MYSQL_OK)
      return false;
  }

  return true;
}

std::string MysqlDataset::EnforceAutoIncrement(std::string sql)
{
  constexpr std::string_view KEY{"integer primary key"};
  constexpr std::string_view SQLITE_KEYWORD{" autoincrement"};

  const size_t loc{ci_find(sql, KEY)};
  if (loc == std::string::npos)
    return sql;

  const size_t end{loc + KEY.size()};
  if (ci_find(std::string_view{sql}.substr(end, SQLITE_KEYWORD.size()), SQLITE_KEYWORD) == 0)
    sql.erase(end, SQLITE_KEYWORD.size());
  sql.insert(end, " auto_increment ");
  return sql;
}

int MysqlDataset::exec(const std::string& sql)
{
  if (!handle())
    throw DbErrors("No Database Connection");
  // Run alone, it would be committed alone
  if (static_cast<MysqlDatabase*>(db)->transaction_lost())
    throw DbErrors("Can't write in a transaction that was rolled back: %s", sql.c_str());
  const std::string qry{EnforceAutoIncrement(sql)};

  exec_res.clear();

  const auto start = std::chrono::steady_clock::now();

  const int res =
      db->setErr(static_cast<MysqlDatabase*>(db)->query_with_reconnect(qry), qry.c_str());

  const auto end = std::chrono::steady_clock::now();
  const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

  CLog::LogFC(LOGDEBUG, LOGDATABASE, "{} ms for query: {}", duration.count(), qry);

  if (res != MYSQL_OK)
  {
    throw DbErrors("%s", db->getErrorMsg());
  }
  else
  {
    //! @todo collect results and store in exec_res
    return res;
  }
}

int MysqlDataset::exec()
{
  return exec(sql);
}

const void* MysqlDataset::getExecRes()
{
  return &exec_res;
}

bool MysqlDataset::query(const std::string& query)
{
  if (!handle())
    throw DbErrors("No Database Connection");

  // Must be a SELECT SQL query
  assert(query.find("SELECT") != std::string::npos || query.find("select") != std::string::npos);

  close();

  size_t loc;

  // mysql doesn't understand CAST(foo as integer) => change to CAST(foo as signed integer)
  std::string qry = query;
  while ((loc = ci_find(qry, "as integer)")) != std::string::npos)
    qry = qry.insert(loc + 3, "signed ");

  MYSQL_RES* stmt = nullptr;

  if (static_cast<MysqlDatabase*>(db)->setErr(
          static_cast<MysqlDatabase*>(db)->query_with_reconnect(qry), qry.c_str()) != MYSQL_OK)
    throw DbErrors("%s", db->getErrorMsg());

  MYSQL* conn = handle();
  stmt = mysql_store_result(conn);
  if (!stmt)
    throw DbErrors("Missing result set!");

  // column headers
  const unsigned int numColumns = mysql_num_fields(stmt);
  MYSQL_FIELD* fields = mysql_fetch_fields(stmt);
  MYSQL_ROW row;
  result.record_header.resize(numColumns);
  for (unsigned int i = 0; i < numColumns; i++)
    result.record_header[i].name = fields[i].name;

  // returned rows
  while ((row = mysql_fetch_row(stmt)))
  { // have a row of data
    auto* res = new sql_record;
    res->resize(numColumns);
    for (unsigned int i = 0; i < numColumns; i++)
    {
      field_value& v = res->at(i);
      switch (fields[i].type)
      {
        case MYSQL_TYPE_LONGLONG:
          if (row[i])
          {
            v.set_asInt64(strtoll(row[i], nullptr, 10));
          }
          else
          {
            v.set_asInt64(0);
          }
          break;
        case MYSQL_TYPE_DECIMAL:
        case MYSQL_TYPE_NEWDECIMAL:
        case MYSQL_TYPE_TINY:
        case MYSQL_TYPE_SHORT:
        case MYSQL_TYPE_INT24:
        case MYSQL_TYPE_LONG:
          if (row[i])
          {
            v.set_asInt(atoi(row[i]));
          }
          else
          {
            v.set_asInt(0);
          }
          break;
        case MYSQL_TYPE_FLOAT:
        case MYSQL_TYPE_DOUBLE:
          if (row[i])
          {
            v.set_asDouble(atof(row[i]));
          }
          else
          {
            v.set_asDouble(0);
          }
          break;
        case MYSQL_TYPE_STRING:
        case MYSQL_TYPE_VAR_STRING:
        case MYSQL_TYPE_VARCHAR:
          if (row[i])
            v.set_asString((const char*)row[i]);
          break;
        case MYSQL_TYPE_TINY_BLOB:
        case MYSQL_TYPE_MEDIUM_BLOB:
        case MYSQL_TYPE_LONG_BLOB:
        case MYSQL_TYPE_BLOB:
          if (row[i])
            v.set_asString((const char*)row[i]);
          break;
        case MYSQL_TYPE_NULL:
        default:
          CLog::Log(LOGDEBUG, "MYSQL: Unknown field type: {}", fields[i].type);
          v.set_asString("", 0);
          v.set_isNull();
          break;
      }
      if (!row[i])
        v.set_isNull();
    }
    result.records.push_back(res);
  }
  mysql_free_result(stmt);
  active = true;
  ds_state = dsSelect;
  this->first();
  return true;
}

void MysqlDataset::open(const std::string& sql)
{
  set_select_sql(sql);
  open();
}

void MysqlDataset::open()
{
  if (!select_sql.empty())
  {
    query(select_sql);
  }
  else
  {
    ds_state = dsInactive;
  }
}

void MysqlDataset::close()
{
  Dataset::close();
  result.clear();
  edit_object->clear();
  fields_object->clear();
  ds_state = dsInactive;
  active = false;
}

void MysqlDataset::cancel()
{
  if ((ds_state == dsInsert) || (ds_state == dsEdit))
  {
    if (!result.record_header.empty())
      ds_state = dsSelect;
    else
      ds_state = dsInactive;
  }
}

int MysqlDataset::num_rows()
{
  return static_cast<int>(result.records.size());
}

bool MysqlDataset::eof()
{
  return feof;
}

bool MysqlDataset::bof()
{
  return fbof;
}

void MysqlDataset::first()
{
  Dataset::first();
  this->fill_fields();
}

void MysqlDataset::last()
{
  Dataset::last();
  fill_fields();
}

void MysqlDataset::prev()
{
  Dataset::prev();
  fill_fields();
}

void MysqlDataset::next()
{
  Dataset::next();
  if (!eof())
    fill_fields();
}

void MysqlDataset::free_row()
{
  if (frecno < 0 || static_cast<unsigned int>(frecno) >= result.records.size())
    return;

  sql_record* row = result.records[frecno];
  if (row)
  {
    delete row;
    result.records[frecno] = nullptr;
  }
}

bool MysqlDataset::seek(int pos)
{
  if (ds_state == dsSelect)
  {
    Dataset::seek(pos);
    fill_fields();
    return true;
  }

  return false;
}

int64_t MysqlDataset::lastinsertid()
{
  if (!handle())
    throw DbErrors("No Database Connection");
  return mysql_insert_id(handle());
}

long MysqlDataset::nextid(const char* seq_name)
{
  if (handle())
    return db->nextid(seq_name);

  return DB_UNEXPECTED_RESULT;
}

void MysqlDataset::interrupt()
{
  // Impossible
}

std::string MysqlDatabase::GetServerDefaultEngine()
{
  // @@default_storage_engine is available since MySQL/MariaDB 5.5
  static constexpr std::string_view query{"SELECT @@default_storage_engine"};
  if (MYSQL_OK == query_with_reconnect(query))
  {
    if (MYSQL_RES* res = mysql_store_result(conn); res != nullptr)
    {
      std::string engine;
      // A row is always expected - don't need to distinguish EOF from error
      if (const MYSQL_ROW row = mysql_fetch_row(res); row != nullptr && row[0] != nullptr)
        engine = row[0];
      mysql_free_result(res);

      if (!engine.empty())
        return engine;
    }
  }
  CLog::Log(LOGWARNING, "MYSQL: Unable to retrieve the server default storage engine ({}).",
            mysql_errno(conn));
  return {};
}

bool MysqlDatabase::ChangeStorageEngine(std::string_view db,
                                        const char* table,
                                        std::string_view targetEngine)
{
  const std::string engineQuery{
      StringUtils::Format("SELECT engine FROM information_schema.tables "
                          "WHERE table_schema = '{}' AND table_name = '{}'",
                          db, table)};

  if (const int ret = query_with_reconnect(engineQuery); ret != MYSQL_OK)
  {
    CLog::LogF(LOGERROR, "Metadata query failed ({})", ret);
    return false;
  }

  MYSQL_RES* res = mysql_store_result(conn);
  if (res == nullptr)
  {
    CLog::LogF(LOGERROR, "Unable to retrieve results");
    return false;
  }

  const MYSQL_ROW row = mysql_fetch_row(res);
  // A row is always expected - don't need to distinguish EOF from error
  const std::string currentEngine = (row != nullptr && row[0] != nullptr) ? row[0] : "";
  mysql_free_result(res);

  if (currentEngine.empty())
  {
    CLog::LogF(LOGERROR, "No current storage engine returned");
    return false;
  }

  if (StringUtils::EqualsNoCase(currentEngine, targetEngine))
  {
    return true;
  }
  else
  {
    CLog::Log(LOGINFO, "MYSQL: Migrating '{}'.`{}` from engine {} to {}.", db, table, currentEngine,
              targetEngine);

    const std::string sqlCmd =
        StringUtils::Format("ALTER TABLE `{}`.`{}` ENGINE = {}", db, table, targetEngine);
    if (const int ret = query_with_reconnect(sqlCmd); ret == MYSQL_OK)
      return true;
    else
      CLog::LogF(LOGERROR, "Can't migrate table {} to engine {} ({})", table, targetEngine, ret);
  }
  return false;
}

std::string MysqlDatabase::ResolveStorageEngine()
{
  const std::string serverDefault = GetServerDefaultEngine();
  if (!serverDefault.empty())
  {
    if (IsBlacklistedEngine(serverDefault))
    {
      CLog::Log(LOGWARNING,
                "MYSQL: Server default storage engine '{}' is blacklisted. Falling back to the "
                "application default.",
                serverDefault);
    }
    else
    {
      CLog::Log(LOGINFO, "MYSQL: Using server default storage engine '{}' for database copy.",
                serverDefault);
      return serverDefault;
    }
  }

  CLog::Log(LOGINFO, "MYSQL: Falling back to {} storage engine for database copy.",
            DEFAULT_STORAGE_ENGINE);
  return std::string{DEFAULT_STORAGE_ENGINE};
}
} // namespace dbiplus
