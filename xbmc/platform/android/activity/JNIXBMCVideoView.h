/*
 *  Copyright (C) 2016 Christian Browet
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/Event.h"
#include "utils/Geometry.h"

#include <cstddef>
#include <cstdint>
#include <memory>

#include <androidjni/Context.h>
#include <androidjni/JNIBase.h>
#include <androidjni/Rect.h>
#include <androidjni/Surface.h>
#include <androidjni/SurfaceHolder.h>

namespace jni
{

class CJNIXBMCVideoView : virtual public CJNIBase, public CJNISurfaceHolderCallback, public CJNIInterfaceImplem<CJNIXBMCVideoView>
{
public:
  enum class CaptureRequestStatus
  {
    Accepted = 0,
    UnsupportedApi = 1,
    InvalidDimensions = 2,
    ViewNotCreated = 3,
    InvalidSurface = 4,
    AlreadyPending = 5,
    TooLarge = 6,
  };

  CJNIXBMCVideoView(const jni::jhobject &object);
  ~CJNIXBMCVideoView() override = default;

  static void RegisterNatives(JNIEnv* env);

  static CJNIXBMCVideoView* createVideoView(CJNISurfaceHolderCallback* callback);

  // CJNISurfaceHolderCallback interface
  void surfaceChanged(CJNISurfaceHolder holder, int format, int width, int height) override;
  void surfaceCreated(CJNISurfaceHolder holder) override;
  void surfaceDestroyed(CJNISurfaceHolder holder) override;

  static void _surfaceChanged(JNIEnv* env, jobject thiz, jobject holder, jint format, jint width, jint height);
  static void _surfaceCreated(JNIEnv* env, jobject thiz, jobject holder);
  static void _surfaceDestroyed(JNIEnv* env, jobject thiz, jobject holder);

  bool waitForSurface(unsigned int millis);
  bool isActive() { return m_surfaceCreated.Signaled(); }
  CJNISurface getSurface();
  /*!
   * \brief Request an asynchronous capture of the video surface.
   * \param width capture width in pixels
   * \param height capture height in pixels
   * \return status explaining whether the request was accepted
   */
  CaptureRequestStatus requestCapture(int width, int height);
  /*!
   * \brief Retrieve the pixels from a completed surface capture.
   * \param pixels receives the captured BGRA pixels, if non-empty
   * \param size receives the number of captured bytes
   * \return true if a capture result is ready; false otherwise
   */
  bool takeCapturePixels(std::unique_ptr<uint8_t[]>& pixels, size_t& size);
  const CRect& getSurfaceRect();
  void setSurfaceRect(const CRect& rect);
  void add();
  void release();
  int ID() const;
  bool isCreated() const;

protected:
  CJNISurfaceHolderCallback* m_callback = nullptr;
  CEvent m_surfaceCreated;
  CRect m_surfaceRect;

private:
  CJNIXBMCVideoView() = default;
};

} // namespace jni
