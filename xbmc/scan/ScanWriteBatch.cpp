/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScanWriteBatch.h"

#include "dbwrappers/Database.h"
#include "utils/log.h"

#include <thread>
#include <utility>

namespace KODI::SCAN
{
namespace
{
//! The savepoint an item of a batch is written after (CScanWriteBatch)
constexpr const char* SAVEPOINT{"item"};
//! How long a batch leaves the database to a writer that waited for its transaction, which tries
//! again every 100 ms: long enough for a sleep that runs late, as on macOS
constexpr std::chrono::milliseconds LETTING_OTHERS_IN{250};
} // namespace

CScanWriteBatch::CScanWriteBatch(CDatabase& database,
                                 const Limit& limit,
                                 std::function<void()> committed)
  : m_database(database),
    m_limit(limit),
    m_onCommit(std::move(committed))
{
}

CScanWriteBatch::~CScanWriteBatch()
{
  Commit();
  if (m_transactions > 0)
    CLog::Log(LOGDEBUG, "Scan: Wrote {} items in {} transactions", m_committed, m_transactions);
}

bool CScanWriteBatch::BeginItem()
{
  if (m_failed)
    return false;

  if (!m_open)
  {
    if (!m_database.BeginTransaction())
    {
      if (m_database.InTransaction())
        m_database.RollbackTransaction();
      m_failed = true;
      return false;
    }
    m_open = true;
    m_begun = std::chrono::steady_clock::now();
  }

  if (!m_database.BeginSavepoint(SAVEPOINT))
  {
    Abandon();
    return false;
  }
  return true;
}

bool CScanWriteBatch::EndItem(bool written, std::function<void()> announce)
{
  if (!written)
  {
    // Those written before it are kept
    if (!m_database.RollbackToSavepoint(SAVEPOINT))
      Abandon();
    return false;
  }
  if (!m_database.ReleaseSavepoint(SAVEPOINT))
  {
    Abandon();
    return false;
  }

  m_written.push_back(std::move(announce));
  // Alone where another connection could add what this one doesn't see, such as the file of the next
  // video as its playback ends, which the library would then have twice
  if (m_database.OthersWriteMeanwhile() || m_written.size() >= m_limit.items ||
      std::chrono::steady_clock::now() - m_begun >= m_limit.time)
    return Commit();
  return true;
}

bool CScanWriteBatch::Commit()
{
  if (!m_open)
    return !m_failed;

  m_open = false;
  ++m_transactions;
  if (m_onCommit)
    m_onCommit();
  std::vector<std::function<void()>> written;
  written.swap(m_written);
  if (!m_database.CommitTransaction())
  {
    if (m_database.InTransaction())
      m_database.RollbackTransaction();
    CLog::Log(LOGERROR, "Scan: The {} items written last couldn't be committed", written.size());
    m_failed = true;
    return false;
  }

  m_committed += written.size();
  for (const std::function<void()>& announce : written)
  {
    if (announce)
      announce();
  }

  // A writer that waited for the transaction to end gets in before the next is begun. It tries
  // again every 100 ms, later where its sleep runs long.
  if (m_database.OthersWaitedSince(m_begun))
    std::this_thread::sleep_for(LETTING_OTHERS_IN);
  return true;
}

void CScanWriteBatch::Abandon()
{
  if (m_database.InTransaction())
    m_database.RollbackTransaction();
  CLog::Log(LOGERROR, "Scan: The {} items written last were lost with their transaction",
            m_written.size());
  m_written.clear();
  m_open = false;
  m_failed = true;
}
} // namespace KODI::SCAN
