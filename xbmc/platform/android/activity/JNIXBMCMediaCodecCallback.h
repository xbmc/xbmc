/*
 *  Copyright (C) 2012-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

#include <androidjni/JNIBase.h>
#include <androidjni/MediaCodec.h>
#include <androidjni/MediaCodecCodecException.h>
#include <androidjni/MediaFormat.h>

namespace jni
{

class CJNIXBMCMediaCodecCallback : public CJNIBase,
                                   public CJNIInterfaceImplem<CJNIXBMCMediaCodecCallback>
{
public:
  CJNIXBMCMediaCodecCallback();
  ~CJNIXBMCMediaCodecCallback() override;

  void Unregister();
  void Reregister();

  static void RegisterNatives(JNIEnv* env);

  virtual void onInputBufferAvailable(int index) = 0;
  virtual void onOutputBufferAvailable(int index, int64_t presentationTimeUs, int flags) = 0;
  virtual void onOutputFormatChanged(CJNIMediaCodec codec, CJNIMediaFormat format) = 0;
  virtual void onError(CJNIMediaCodec codec, CJNIMediaCodecCodecException e) = 0;
  virtual void onStartError() {}

  void resetGeneration();
  void flushAndRestart(const CJNIMediaCodec& codec);

protected:
  static void _onInputBufferAvailable(JNIEnv* env, jobject thiz, jint index);
  static void _onOutputBufferAvailable(
      JNIEnv* env, jobject thiz, jint index, jlong presentationTimeUs, jint flags);
  static void _onOutputFormatChanged(JNIEnv* env, jobject thiz, jobject codec, jobject format);
  static void _onError(JNIEnv* env, jobject thiz, jobject codec, jobject e);
  static void _onStartError(JNIEnv* env, jobject thiz);
};

} // namespace jni
