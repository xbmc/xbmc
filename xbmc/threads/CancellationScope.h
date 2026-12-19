/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <functional>
#include <utility>

/*!
 \brief Lets the code that runs something on a thread tell the blocking operations it calls, which
 may be several layers down, when to give up.

 CThread's own stop flag only says that the thread is to end. An owner that runs work on a thread
 it keeps (CBackgroundInfoLoader, which is stopped through its own flag, or has to get an item back
 while the thread is working on it) uses a scope instead, and an operation that can be abandoned
 asks CCancellationScope::IsCancelled() where it waits.

 Scopes nest, and a scope only covers the thread that constructed it.
 */
class CCancellationScope
{
public:
  using Check = std::function<bool()>;

  //! \param check is called on this thread, often, from the operations that wait: it has to be quick
  explicit CCancellationScope(Check check) : m_check(std::move(check)), m_outer(Current())
  {
    Current() = this;
  }
  ~CCancellationScope() { Current() = m_outer; }

  CCancellationScope(const CCancellationScope&) = delete;
  CCancellationScope& operator=(const CCancellationScope&) = delete;

  //! Whether any scope the calling thread is in asks to give up
  static bool IsCancelled()
  {
    for (const CCancellationScope* scope{Current()}; scope; scope = scope->m_outer)
    {
      if (scope->m_check && scope->m_check())
        return true;
    }
    return false;
  }

private:
  static CCancellationScope*& Current()
  {
    static thread_local CCancellationScope* current{nullptr};
    return current;
  }

  Check m_check;
  CCancellationScope* m_outer;
};
