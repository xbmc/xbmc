/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/capture/CaptureTypes.h"

#include <deque>
#include <functional>
#include <utility>

class CMediaCodecSurfaceCaptureQueue
{
public:
  using Callback = std::function<void(KODI::RENDERING::CAPTURE::CaptureResult)>;
  using CancellationCheck = std::function<bool()>;

  struct PendingCapture
  {
    unsigned int width;
    unsigned int height;
    Callback callback;
    CancellationCheck isCancelled;
  };

  void Push(unsigned int width,
            unsigned int height,
            Callback callback,
            CancellationCheck isCancelled)
  {
    m_pending.push_back({width, height, std::move(callback), std::move(isCancelled)});
  }

  bool empty() const { return m_pending.empty(); }

  const PendingCapture& front() const { return m_pending.front(); }

  void CompleteFront(KODI::RENDERING::CAPTURE::CaptureResult result)
  {
    auto capture = PopFront();
    capture.callback(std::move(result));
  }

  void FailFront() { CompleteFront({}); }

  void DiscardFront() { PopFront(); }

  void DiscardCancelled()
  {
    while (!m_pending.empty() && m_pending.front().isCancelled && m_pending.front().isCancelled())
      DiscardFront();
  }

  void FailAll()
  {
    std::deque<PendingCapture> pending;
    pending.swap(m_pending);
    while (!pending.empty())
    {
      auto capture = std::move(pending.front());
      pending.pop_front();
      capture.callback({});
    }
  }

private:
  PendingCapture PopFront()
  {
    auto capture = std::move(m_pending.front());
    m_pending.pop_front();
    return capture;
  }

  std::deque<PendingCapture> m_pending;
};
