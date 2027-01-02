/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>

#include <androidjni/JNIBase.h>

class CJNIClassLoader;

namespace jni
{

class CJNIXBMCVideoViewPixelCopyFinishedListener : public CJNIBase
{
public:
  explicit CJNIXBMCVideoViewPixelCopyFinishedListener(CJNIClassLoader& loader);
  ~CJNIXBMCVideoViewPixelCopyFinishedListener() override;

  void registerInstance(
      const std::shared_ptr<CJNIXBMCVideoViewPixelCopyFinishedListener>& instance);

  virtual void onPixelCopyFinished(int copyResult) = 0;

protected:
  static void _onPixelCopyFinished(JNIEnv* env, jobject thiz, jint copyResult);
};

} // namespace jni
