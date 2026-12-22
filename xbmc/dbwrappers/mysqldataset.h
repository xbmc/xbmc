/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dataset.h"

#include <string>
#include <string_view>

#ifdef HAS_MYSQL
#include <mysql/mysql.h>
#elif defined(HAS_MARIADB)
#include <mysql.h>
#endif

namespace dbiplus
{
/***************** Class MysqlDatabase definition ******************

       class 'MysqlDatabase' connects with MySQL-server

******************************************************************/
class MysqlDatabase : public Database
{
protected:
  /* connect descriptor */
  MYSQL* conn{nullptr};
  bool _in_transaction{false};
  //! The transaction begun has ended without its commit or rollback: it couldn't be begun, its
  //! connection was lost, the server rolled it back to end a deadlock, or a statement in it timed out
  //! waiting for a lock. Nothing more is written in it, and its commit fails.
  bool _transaction_lost{false};

public:
  /* default constructor */
  MysqlDatabase();
  /* destructor */
  ~MysqlDatabase() override;

  Dataset* CreateDataset() override;

  /* func. returns connection handle with MySQL-server */
  MYSQL* getHandle() { return conn; }
  /* func. returns current status about MySQL-server connection */
  int status() override;
  int setErr(int err_code, const char* qry) override;

  /* func. connects to database-server */
  int connect(bool create) override;
  /* func. disconnects from database-server */
  void disconnect() override;
  /* func. creates new database */
  int create() override;
  /* func. deletes database */
  int drop() override;
  /* check if database exists (ie has tables/views defined) */
  bool exists() override;

  /* \brief copy database */
  int copy(const char* backup_name) override;

  /* \brief drop all extra analytics from database */
  int drop_analytics() override;

  long nextid(const char* seq_name) override;

  /* virtual methods for transaction */

  void start_transaction() override;
  void commit_transaction() override;
  void rollback_transaction() override;

  /* virtual methods for formatting */
  std::string vprepare(std::string_view format, va_list args) override;

  bool in_transaction() override { return _in_transaction; }
  /*!
   \brief Whether the transaction begun has ended without its commit or rollback, so that what is
   written now would be committed alone, statement by statement
   */
  bool transaction_lost() const { return _in_transaction && _transaction_lost; }
  int query_with_reconnect(std::string_view query);
  void configure_connection();

private:
  /*!
   * \brief Connect to the server with just the user's credentials, on a new handle.
   * \return true for success, false for failure, after which mysql_errno(conn) says why.
   */
  bool ConnectToServer();

  char et_getdigit(double* val, int* cnt) const;
  std::string mysql_vmprintf(const char* zFormat, va_list ap);

  /*!
   * \brief Query the server's default storage engine.
   * \return the server's default storage engine, empty in case of error.
   */
  std::string GetServerDefaultEngine();

  /*!
   * \brief Set the storage engine of a table.
   *        No action if \p targetEngine is already the engine of the table.
   * \param[in] db Schema/database name containing the table.
   * \param[in] table Table name
   * \param[in] targetEngine Engine name to set
   * \return true for success or no change necessary, false for failure.
   */
  bool ChangeStorageEngine(std::string_view db, const char* table, std::string_view targetEngine);

  /*!
   * \brief Resolve the storage engine to use when copying tables.
   *        Use the server default if not blacklisted with fallback to hardcoded default
   * \return Resolved engine name, never empty.
   */
  std::string ResolveStorageEngine();
};

/***************** Class MysqlDataset definition *******************

       class 'MysqlDataset' does a query to MySQL-server

******************************************************************/

class MysqlDataset : public Dataset
{
protected:
  MYSQL* handle();

  /* Makes direct queries to database */
  virtual void make_query(StringList& _sql);
  /* Makes direct inserts into database */
  void make_insert() override;
  /* Edit SQL */
  void make_edit() override;
  /* Delete SQL */
  void make_deletion() override;

  /* This function works only with MySQL database
  Filling the fields information from select statement */
  void fill_fields() override;
  /* Changing field values during dataset navigation */
  virtual void free_row(); // free the memory allocated for the current row

public:
  /* constructor */
  using Dataset::Dataset;

  /* destructor */
  ~MysqlDataset() override;

  /*! \brief Declare the first integer primary key auto_increment, taking the place of SQLite's
   AUTOINCREMENT where the statement carries it.
   */
  static std::string EnforceAutoIncrement(std::string sql);

  /* set autorefresh boolean value (if true - refresh the data after edit()
or insert() operations default = false) */
  void set_autorefresh(bool val);

  /* opens a query  & then sets a query results */
  void open() override;
  void open(const std::string& sql) override;
  /* func. executes a query without results to return */
  int exec() override;
  int exec(const std::string& sql) override;
  const void* getExecRes() override;
  /* as open, but with our query exec Sql */
  bool query(const std::string& query) override;
  /* func. closes a query */
  void close() override;
  /* Cancel changes, made in insert or edit states of dataset */
  void cancel() override;
  /* last insert id */
  int64_t lastinsertid() override;
  /* sequence numbers */
  long nextid(const char* seq_name) override;
  /* sequence numbers */
  int num_rows() override;
  /* interrupt any pending database operation  */
  void interrupt() override;

  bool bof() override;
  bool eof() override;
  void first() override;
  void last() override;
  void prev() override;
  void next() override;
  /* Go to record No (starting with 0) */
  bool seek(int pos = 0) override;

  bool dropIndex(const char* table, const char* index) override;
};
} // namespace dbiplus
