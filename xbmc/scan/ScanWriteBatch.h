/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <vector>

class CDatabase;

namespace KODI::SCAN
{
/*!
 \brief The items of a folder written in one transaction while the scan has the next ready to
 write, rather than a transaction each. The transaction is committed before the scan waits for
 an item, reads a disc or calls the scraper, at the batch's limit, and as the batch ends, so that
 the database isn't held while the scan waits on anything else. Where other connections can write
 meanwhile, as to a MySQL or MariaDB server (CDatabase::OthersWriteMeanwhile()), each item is
 committed alone as it ends. Each item is written after a savepoint of its own, so that one that
 can't be written is undone alone. An item is counted and announced once its transaction is
 committed.
 */
class CScanWriteBatch
{
public:
  //! The most items a transaction holds, and the longest it is held for, before it is committed
  struct Limit
  {
    size_t items{100};
    std::chrono::milliseconds time{1000};
  };

  /*!
   \param database written in; the caller holds it open while the batch lives, as a connection
   closed rolls back its transaction
   \param limit read as each item ends, so it may change while the batch lives (kept by reference)
   \param committed called as the batch is about to commit a transaction, so also for one whose
   commit then fails, and before its items are announced. Not called for a transaction lost before
   its commit.
   */
  CScanWriteBatch(CDatabase& database, const Limit& limit, std::function<void()> committed = {});
  //! Commits the items written, and does not close the database
  ~CScanWriteBatch();
  CScanWriteBatch(const CScanWriteBatch&) = delete;
  CScanWriteBatch& operator=(const CScanWriteBatch&) = delete;

  //! \brief Begin the write of an item \return false where it can't be written in the batch
  bool BeginItem();
  /*!
   \brief End the write of an item
   \param written whether it was written, else what was written of it is undone
   \param announce called once the item is committed, to count and announce it
   \return whether it is written, as it may have been committed already: at the batch's limit, or
   alone where other connections can write meanwhile
   */
  bool EndItem(bool written, std::function<void()> announce);
  /*!
   \brief Commit the items written
   \return false where the batch has failed: no item it held is written, and no more can be
   */
  bool Commit();

private:
  //! \brief The transaction is lost, with the items it held
  void Abandon();

  CDatabase& m_database;
  const Limit& m_limit;
  const std::function<void()> m_onCommit;
  bool m_open{false};
  bool m_failed{false};
  std::chrono::steady_clock::time_point m_begun;
  //! What announces each item written in the transaction, once committed
  std::vector<std::function<void()>> m_written;
  size_t m_committed{0};
  size_t m_transactions{0};
};
} // namespace KODI::SCAN
