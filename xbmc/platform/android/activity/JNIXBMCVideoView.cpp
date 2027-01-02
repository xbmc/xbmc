/*
 *  Copyright (C) 2016 Christian Browet
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JNIXBMCVideoView.h"

#include "CompileInfo.h"
#include "JNIXBMCVideoViewPixelCopyFinishedListener.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <chrono>
#include <mutex>
#include <utility>
#include <vector>

#include <androidjni/Bitmap.h>
#include <androidjni/Build.h>
#include <androidjni/Context.h>
#include <androidjni/Matrix.h>
#include <androidjni/PixelCopy.h>
#include <androidjni/Rect.h>
#include <androidjni/Surface.h>
#include <androidjni/jutils-details.hpp>

using namespace jni;

namespace jni
{

namespace
{
std::mutex g_videoViewInstanceMutex;

bool ClearCaptureException(JNIEnv* env, const char* message)
{
  if (!env->ExceptionCheck())
    return false;

  env->ExceptionDescribe();
  env->ExceptionClear();
  CLog::Log(LOGWARNING, "XBMCVideoView {}", message);
  return true;
}

CJNIBitmap CreateScaledBitmapRegion(const CJNIBitmap& source,
                                    int left,
                                    int top,
                                    int width,
                                    int height,
                                    int scaledWidth,
                                    int scaledHeight)
{
  CJNIMatrix matrix;
  matrix.setScale(static_cast<float>(scaledWidth) / width,
                  static_cast<float>(scaledHeight) / height);
  return CJNIBitmap::createBitmap(source, left, top, width, height, matrix, true);
}

jhobject GetPixelCopyHandler()
{
  static jhobject handler = []
  {
    const jhobject looper =
        call_static_method<jhobject>("android/os/Looper", "getMainLooper", "()Landroid/os/Looper;");
    jhobject result = new_object("android/os/Handler", "<init>", "(Landroid/os/Looper;)V", looper);
    result.setGlobal();
    return result;
  }();
  return handler;
}

class CVideoViewPixelCopyListener final
  : public CJNIXBMCVideoViewPixelCopyFinishedListener,
    public std::enable_shared_from_this<CVideoViewPixelCopyListener>
{
public:
  CVideoViewPixelCopyListener(CJNIClassLoader& loader,
                              const CJNIBitmap& bitmap,
                              bool crop,
                              int left,
                              int top,
                              int cropWidth,
                              int cropHeight,
                              int width,
                              int height,
                              CJNIXBMCVideoView::CaptureCallback callback)
    : CJNIXBMCVideoViewPixelCopyFinishedListener(loader),
      m_bitmap(bitmap.get_raw()),
      m_crop(crop),
      m_left(left),
      m_top(top),
      m_cropWidth(cropWidth),
      m_cropHeight(cropHeight),
      m_width(width),
      m_height(height),
      m_callback(std::move(callback))
  {
  }

  void onPixelCopyFinished(int copyResult) override
  {
    [[maybe_unused]] const auto keepAlive = shared_from_this();
    std::unique_ptr<uint8_t[]> pixels;
    if (copyResult == CJNIPixelCopy::SUCCESS)
    {
      CJNIBitmap output = m_crop ? CreateScaledBitmapRegion(m_bitmap, m_left, m_top, m_cropWidth,
                                                            m_cropHeight, m_width, m_height)
                                 : CJNIBitmap(m_bitmap.get_raw());
      JNIEnv* env = xbmc_jnienv();
      if (!ClearCaptureException(env, "failed to create cropped capture bitmap") && output)
      {
        const std::vector<int> argb = output.getPixels(m_width, m_height);
        if (!ClearCaptureException(env, "failed to read capture bitmap") &&
            argb.size() == static_cast<size_t>(m_width) * m_height)
        {
          pixels = std::make_unique<uint8_t[]>(argb.size() * 4);
          for (size_t i = 0; i < argb.size(); ++i)
          {
            const uint32_t color = static_cast<uint32_t>(argb[i]);
            pixels[i * 4] = static_cast<uint8_t>(color);
            pixels[i * 4 + 1] = static_cast<uint8_t>(color >> 8);
            pixels[i * 4 + 2] = static_cast<uint8_t>(color >> 16);
            pixels[i * 4 + 3] = static_cast<uint8_t>(color >> 24);
          }
        }
      }
      if (m_crop && output)
        output.recycle();
    }

    if (m_bitmap)
      m_bitmap.recycle();
    m_callback(std::move(pixels));
    m_keepAlive.reset();
  }

  void retainUntilCallback(const std::shared_ptr<CVideoViewPixelCopyListener>& listener)
  {
    m_keepAlive = listener;
  }

private:
  std::shared_ptr<CVideoViewPixelCopyListener> m_keepAlive;
  CJNIBitmap m_bitmap;
  bool m_crop;
  int m_left;
  int m_top;
  int m_cropWidth;
  int m_cropHeight;
  int m_width;
  int m_height;
  CJNIXBMCVideoView::CaptureCallback m_callback;
};
} // namespace
} // namespace jni

static std::string s_className = std::string(CCompileInfo::GetClass()) + "/XBMCVideoView";

void CJNIXBMCVideoView::RegisterNatives(JNIEnv* env)
{
  jclass cClass = env->FindClass(s_className.c_str());
  if(cClass)
  {
    JNINativeMethod methods[] =
    {
      {"_surfaceChanged", "(Landroid/view/SurfaceHolder;III)V", (void*)&CJNIXBMCVideoView::_surfaceChanged},
      {"_surfaceCreated", "(Landroid/view/SurfaceHolder;)V", (void*)&CJNIXBMCVideoView::_surfaceCreated},
      {"_surfaceDestroyed", "(Landroid/view/SurfaceHolder;)V", (void*)&CJNIXBMCVideoView::_surfaceDestroyed}
    };

    env->RegisterNatives(cClass, methods, sizeof(methods)/sizeof(methods[0]));
  }
}

CJNIXBMCVideoView::CJNIXBMCVideoView(const jni::jhobject &object)
  : CJNIBase(object)
{
}

std::shared_ptr<CJNIXBMCVideoView> CJNIXBMCVideoView::createVideoView(
    CJNISurfaceHolderCallback* callback)
{
  std::string signature = "()L" + s_className + ";";

  auto pvw = std::shared_ptr<CJNIXBMCVideoView>(new CJNIXBMCVideoView(call_static_method<jhobject>(
      xbmc_jnienv(), CJNIContext::getClassLoader().loadClass(ToDotClassName(s_className)),
      "createVideoView", signature.c_str())));
  if (!*pvw)
  {
    CLog::Log(LOGERROR, "Cannot instantiate VideoView!!");
    return {};
  }

  {
    std::lock_guard lock(g_videoViewInstanceMutex);
    add_instance(pvw->get_raw(), pvw.get());
  }
  pvw->m_callback = callback;
  if (pvw->isCreated())
    pvw->m_surfaceCreated.Set();
  pvw->add();

  return pvw;
}

std::shared_ptr<CJNIXBMCVideoView> CJNIXBMCVideoView::FindInstance(jobject object)
{
  std::lock_guard lock(g_videoViewInstanceMutex);
  auto* instance = find_instance(object);
  return instance ? instance->shared_from_this() : nullptr;
}

void CJNIXBMCVideoView::_surfaceChanged(JNIEnv *env, jobject thiz, jobject holder, jint format, jint width, jint height )
{
  (void)env;

  const auto inst = FindInstance(thiz);
  if (inst)
    inst->surfaceChanged(CJNISurfaceHolder(jhobject::fromJNI(holder)), format, width, height);
}

void CJNIXBMCVideoView::_surfaceCreated(JNIEnv* env, jobject thiz, jobject holder)
{
  (void)env;

  const auto inst = FindInstance(thiz);
  if (inst)
    inst->surfaceCreated(CJNISurfaceHolder(jhobject::fromJNI(holder)));
}

void CJNIXBMCVideoView::_surfaceDestroyed(JNIEnv* env, jobject thiz, jobject holder)
{
  (void)env;

  const auto inst = FindInstance(thiz);
  if (inst)
    inst->surfaceDestroyed(CJNISurfaceHolder(jhobject::fromJNI(holder)));
}

void CJNIXBMCVideoView::surfaceChanged(CJNISurfaceHolder holder, int format, int width, int height)
{
  std::lock_guard lock(m_callbackMutex);
  if (m_callback)
    m_callback->surfaceChanged(holder, format, width, height);
}

void CJNIXBMCVideoView::surfaceCreated(CJNISurfaceHolder holder)
{
  std::lock_guard lock(m_callbackMutex);
  if (m_callback)
    m_callback->surfaceCreated(holder);
  m_surfaceCreated.Set();
}

void CJNIXBMCVideoView::surfaceDestroyed(CJNISurfaceHolder holder)
{
  m_surfaceCreated.Reset();
  std::lock_guard lock(m_callbackMutex);
  if (m_callback)
    m_callback->surfaceDestroyed(holder);
}

bool CJNIXBMCVideoView::waitForSurface(unsigned int millis)
{
  return m_surfaceCreated.Wait(std::chrono::milliseconds(millis));
}

void CJNIXBMCVideoView::add()
{
  call_method<void>(m_object,
                    "add", "()V");
}

void CJNIXBMCVideoView::release()
{
  {
    std::lock_guard lock(m_callbackMutex);
    m_callback = nullptr;
  }
  {
    std::lock_guard lock(g_videoViewInstanceMutex);
    remove_instance(this);
  }
  call_method<void>(m_object, "release", "()V");
}

CJNISurface CJNIXBMCVideoView::getSurface()
{
  return call_method<jhobject>(m_object,
                               "getSurface", "()Landroid/view/Surface;");
}

CJNIXBMCVideoView::CaptureRequestStatus CJNIXBMCVideoView::requestCapture(int sourceWidth,
                                                                          int sourceHeight,
                                                                          int left,
                                                                          int top,
                                                                          int cropWidth,
                                                                          int cropHeight,
                                                                          unsigned int width,
                                                                          unsigned int height,
                                                                          CaptureCallback callback)
{
  if (CJNIBuild::SDK_INT < 24 || !callback || sourceWidth <= 0 || sourceHeight <= 0 ||
      cropWidth <= 0 || cropHeight <= 0 || width == 0 || height == 0)
    return CaptureRequestStatus::FAILED;

  const bool viewCreated = isCreated();
  if (ClearCaptureException(xbmc_jnienv(), "failed to check video view state"))
    return CaptureRequestStatus::FAILED;
  if (!viewCreated)
  {
    callback({});
    return CaptureRequestStatus::TEMPORARILY_UNAVAILABLE;
  }

  CJNISurface surface = getSurface();
  if (ClearCaptureException(xbmc_jnienv(), "failed to get video surface"))
    return CaptureRequestStatus::FAILED;
  if (!surface.get_raw())
  {
    callback({});
    return CaptureRequestStatus::TEMPORARILY_UNAVAILABLE;
  }

  const bool surfaceValid = surface.isValid();
  if (ClearCaptureException(xbmc_jnienv(), "failed to check video surface state"))
    return CaptureRequestStatus::FAILED;
  if (!surfaceValid)
  {
    callback({});
    return CaptureRequestStatus::TEMPORARILY_UNAVAILABLE;
  }

  const bool crop = left != 0 || top != 0 || cropWidth != sourceWidth || cropHeight != sourceHeight;
  const int bitmapWidth = crop ? sourceWidth : static_cast<int>(width);
  const int bitmapHeight = crop ? sourceHeight : static_cast<int>(height);
  CJNIBitmap bitmap = CJNIBitmap::createBitmap(bitmapWidth, bitmapHeight, CJNIBitmap::ARGB_8888);
  if (ClearCaptureException(xbmc_jnienv(), "failed to allocate capture bitmap") || !bitmap)
    return CaptureRequestStatus::FAILED;
  jhobject bitmapObject = bitmap.get_raw();
  bitmapObject.setGlobal();
  CJNIBitmap globalBitmap(bitmapObject);

  CJNIClassLoader loader = CJNIContext::getClassLoader();
  auto listener = std::make_shared<CVideoViewPixelCopyListener>(loader, globalBitmap, crop, left,
                                                                top, cropWidth, cropHeight, width,
                                                                height, std::move(callback));
  if (!*listener || ClearCaptureException(xbmc_jnienv(), "failed to create PixelCopy listener"))
  {
    bitmap.recycle();
    return CaptureRequestStatus::FAILED;
  }
  listener->registerInstance(listener);
  listener->retainUntilCallback(listener);

  CJNIPixelCopy::request(surface, globalBitmap, listener->get_raw(), GetPixelCopyHandler());

  if (ClearCaptureException(xbmc_jnienv(), "PixelCopy request failed"))
    listener->onPixelCopyFinished(-1);
  return CaptureRequestStatus::SUBMITTED;
}

const CRect& CJNIXBMCVideoView::getSurfaceRect()
{
  return m_surfaceRect;
}

void CJNIXBMCVideoView::setSurfaceRect(const CRect& rect)
{
  call_method<void>(m_object,
                    "setSurfaceRect", "(IIII)V", int(rect.x1), int(rect.y1), int(rect.x2), int(rect.y2));
  m_surfaceRect = rect;
}

bool CJNIXBMCVideoView::isCreated() const
{
  return get_field<jboolean>(m_object, "mIsCreated");
}

