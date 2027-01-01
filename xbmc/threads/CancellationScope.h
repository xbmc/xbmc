/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <utility>

/*!
 \brief Lets the code that runs something on a thread tell the blocking operations it calls, which
 may be several layers down, when to give up.

 CThread's own stop flag only says that the thread is to end. An owner that runs work on a thread
 it keeps (CBackgroundInfoLoader, which is stopped through its own flag, or has to get an item back
 while the thread is working on it) uses a scope instead, and an operation that can be abandoned
 asks CCancellationScope::GetRequest() where it waits, and calls SetGivenUp() if it gives up.

 Scopes nest, and a scope only covers the thread that constructed it.
 */
class CCancellationScope
{
public:
  struct Request
  {
    std::chrono::steady_clock::time_point since; //!< when the owner first asked
    bool waitedFor{false}; //!< whether another thread is blocked until the work ends
  };

  //! \return the request to give up, none if there is none
  using Check = std::function<std::optional<Request>()>;

  //! \param check is called on this thread, often, from the operations that wait: it has to be quick
  explicit CCancellationScope(Check check) : m_check(std::move(check)), m_outer(Current())
  {
    Current() = this;
  }
  ~CCancellationScope() { Current() = m_outer; }

  CCancellationScope(const CCancellationScope&) = delete;
  CCancellationScope& operator=(const CCancellationScope&) = delete;

  //! The oldest request of the scopes the calling thread is in
  static std::optional<Request> GetRequest()
  {
    std::optional<Request> oldest;
    for (const CCancellationScope* scope{Current()}; scope; scope = scope->m_outer)
    {
      const std::optional<Request> request{scope->m_check ? scope->m_check() : std::nullopt};
      if (!request)
        continue;
      if (!oldest)
        oldest = request;
      else
      {
        if (request->since < oldest->since)
          oldest->since = request->since;
        oldest->waitedFor = oldest->waitedFor || request->waitedFor;
      }
    }
    return oldest;
  }

  //! Whether any scope the calling thread is in asks to give up
  static bool IsCancelled() { return GetRequest().has_value(); }

  //! Tells the scopes the calling thread is in that work was left undone on their request
  static void SetGivenUp()
  {
    for (CCancellationScope* scope{Current()}; scope; scope = scope->m_outer)
      scope->m_givenUp = true;
  }

  bool HasGivenUp() const { return m_givenUp; }

private:
  static CCancellationScope*& Current()
  {
    static thread_local CCancellationScope* current{nullptr};
    return current;
  }

  Check m_check;
  CCancellationScope* m_outer;
  bool m_givenUp{false};
};
