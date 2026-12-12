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

namespace jni
{
enum class PixelCopyCaptureStatus
{
  Pending,
  Retry,
  Ready,
};

enum class PixelCopyCaptureDecision
{
  Wait,
  Retry,
  Complete,
  Fail,
};

inline PixelCopyCaptureDecision DecidePixelCopyCapture(
    PixelCopyCaptureStatus status,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point deadline,
    std::chrono::steady_clock::time_point completedAt,
    size_t pixelSize,
    size_t expectedPixelSize)
{
  switch (status)
  {
    case PixelCopyCaptureStatus::Pending:
      return now < deadline ? PixelCopyCaptureDecision::Wait : PixelCopyCaptureDecision::Fail;
    case PixelCopyCaptureStatus::Retry:
      return now < deadline ? PixelCopyCaptureDecision::Retry : PixelCopyCaptureDecision::Fail;
    case PixelCopyCaptureStatus::Ready:
      return completedAt <= deadline && pixelSize == expectedPixelSize
                 ? PixelCopyCaptureDecision::Complete
                 : PixelCopyCaptureDecision::Fail;
  }
  return PixelCopyCaptureDecision::Fail;
}
} // namespace jni
