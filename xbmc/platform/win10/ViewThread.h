/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/win10/AsyncHelpers.h"

#include <exception>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.UI.Core.h>

namespace KODI::PLATFORM::WINDOWS10
{
/*!
 * \brief Runs work on the thread of the app's view and waits for it to finish.
 *
 * The CoreWindow and the objects that *::GetForCurrentView() returns only work on that thread,
 * while Kodi runs on threads of its own. Exceptions from the work are rethrown to the caller.
 */
template<typename Work>
auto RunOnViewThread(Work&& work) -> std::invoke_result_t<Work&>
{
  using Result = std::invoke_result_t<Work&>;
  using namespace winrt::Windows::UI::Core;

  const CoreDispatcher dispatcher =
      winrt::Windows::ApplicationModel::Core::CoreApplication::MainView().Dispatcher();
  if (dispatcher.HasThreadAccess())
    return work();

  // the dispatcher fails fast on an exception, so it is handed back to the caller instead
  std::optional<std::conditional_t<std::is_void_v<Result>, std::monostate, Result>> result;
  std::exception_ptr error;
  bool executed = false;
  Wait(dispatcher.RunAsync(CoreDispatcherPriority::High,
                           [&]
                           {
                             executed = true;
                             try
                             {
                               if constexpr (std::is_void_v<Result>)
                                 work();
                               else
                                 result.emplace(work());
                             }
                             catch (...)
                             {
                               error = std::current_exception();
                             }
                           }));
  if (error)
    std::rethrow_exception(error);
  // the dispatcher completes the operation without running it when it shuts down
  if (!executed)
    throw winrt::hresult_error(E_ABORT, L"the view's thread did not run the work");
  if constexpr (!std::is_void_v<Result>)
    return std::move(*result);
}
} // namespace KODI::PLATFORM::WINDOWS10
