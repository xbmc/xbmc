/*
 *  Copyright (C) 2016 Christian Browet
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JNIXBMCVideoView.h"

#include "CompileInfo.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <list>
#include <new>
#include <system_error>
#include <thread>

#include <androidjni/Bitmap.h>
#include <androidjni/Build.h>
#include <androidjni/Context.h>
#include <androidjni/PixelCopy.h>
#include <androidjni/PixelCopyOnPixelCopyFinishedListener.h>
#include <androidjni/Rect.h>
#include <androidjni/Surface.h>
#include <androidjni/SurfaceView.h>
#include <androidjni/jutils-details.hpp>

using namespace jni;

namespace jni
{

struct CJNIXBMCVideoViewCaptureState
{
  std::mutex mutex;
  bool pending{true};
  bool ready{false};
  bool retryRequested{false};
  uint32_t generation{0};
  std::unique_ptr<uint8_t[]> pixels;
  size_t size{0};
  std::chrono::steady_clock::time_point completedAt;
};

namespace
{
std::mutex g_videoViewInstanceMutex;
constexpr size_t MAX_CAPTURE_WORKING_SET_BYTES = 128 * 1024 * 1024;
constexpr size_t BYTES_PER_CAPTURE_PIXEL = 12;
constexpr int PIXEL_COPY_ERROR_SOURCE_NO_DATA = 3;

void CompleteCapture(const std::shared_ptr<CJNIXBMCVideoViewCaptureState>& state,
                     std::unique_ptr<uint8_t[]> pixels = {},
                     size_t size = 0)
{
  std::lock_guard lock(state->mutex);
  if (!state->pending)
    return;

  state->pixels = std::move(pixels);
  state->size = size;
  state->pending = false;
  state->ready = true;
  state->completedAt = std::chrono::steady_clock::now();
}

void RetryCapture(const std::shared_ptr<CJNIXBMCVideoViewCaptureState>& state)
{
  std::lock_guard lock(state->mutex);
  if (state->pending)
    state->retryRequested = true;
}

bool ClearCaptureException(JNIEnv* env, const char* message)
{
  if (!env->ExceptionCheck())
    return false;

  env->ExceptionDescribe();
  env->ExceptionClear();
  CLog::Log(LOGWARNING, "XBMCVideoView {}", message);
  return true;
}

class CVideoViewPixelCopyListener final
  : public ::CJNIPixelCopyOnPixelCopyFinishedListener,
    public std::enable_shared_from_this<CVideoViewPixelCopyListener>
{
public:
  CVideoViewPixelCopyListener(CJNIClassLoader& loader,
                              std::weak_ptr<CJNIXBMCVideoViewCaptureState> state,
                              const CJNIBitmap& bitmap,
                              bool crop,
                              int left,
                              int top,
                              int sourceWidth,
                              int sourceHeight,
                              int width,
                              int height)
    : ::CJNIPixelCopyOnPixelCopyFinishedListener(loader),
      m_state(std::move(state)),
      m_bitmap(bitmap.get_raw()),
      m_crop(crop),
      m_left(left),
      m_top(top),
      m_sourceWidth(sourceWidth),
      m_sourceHeight(sourceHeight),
      m_width(width),
      m_height(height)
  {
  }

  void onPixelCopyFinished(int copyResult) override
  {
    [[maybe_unused]] const auto keepAlive = shared_from_this();
    std::unique_ptr<uint8_t[]> pixels;
    bool captureBitmapRecycled = false;
    const size_t pixelCount = static_cast<size_t>(m_width) * m_height;
    const size_t pixelBytes = pixelCount * 4;

    if (copyResult == CJNIPixelCopy::SUCCESS)
    {
      std::unique_ptr<CJNIBitmap> outputBitmap;
      try
      {
        if (m_crop)
        {
          outputBitmap = std::make_unique<CJNIBitmap>(CJNIBitmap::createScaledBitmapRegion(
              m_bitmap, m_left, m_top, m_sourceWidth, m_sourceHeight, m_width, m_height, true));
        }
        else
          outputBitmap = std::make_unique<CJNIBitmap>(m_bitmap.get_raw());

        JNIEnv* env = xbmc_jnienv();
        const bool bitmapError = ClearCaptureException(env, "failed to create capture bitmap");
        if (outputBitmap && *outputBitmap && !bitmapError)
        {
          const jhintArray argb = outputBitmap->getPixels(m_width, m_height);
          if (!ClearCaptureException(env, "failed to read capture bitmap"))
          {
            pixels.reset(new (std::nothrow) uint8_t[pixelBytes]);
            if (pixels)
            {
              constexpr size_t PIXELS_PER_READ = 4096;
              std::array<jint, PIXELS_PER_READ> colors;
              bool pixelReadError = false;
              for (size_t start = 0; start < pixelCount; start += PIXELS_PER_READ)
              {
                const size_t count = std::min(PIXELS_PER_READ, pixelCount - start);
                env->GetIntArrayRegion(argb.get(), static_cast<jsize>(start),
                                       static_cast<jsize>(count), colors.data());
                if (ClearCaptureException(env, "failed to read capture bitmap"))
                {
                  pixelReadError = true;
                  break;
                }

                for (size_t i = 0; i < count; ++i)
                {
                  const uint32_t color = static_cast<uint32_t>(colors[i]);
                  const size_t offset = (start + i) * 4;
                  pixels[offset] = static_cast<uint8_t>(color);
                  pixels[offset + 1] = static_cast<uint8_t>(color >> 8);
                  pixels[offset + 2] = static_cast<uint8_t>(color >> 16);
                  pixels[offset + 3] = static_cast<uint8_t>(color >> 24);
                }
              }
              if (pixelReadError)
                pixels.reset();
            }
            else
              CLog::Log(LOGWARNING, "XBMCVideoView capture allocation failed");
          }
        }
      }
      catch (const std::bad_alloc&)
      {
        CLog::Log(LOGWARNING, "XBMCVideoView capture allocation failed");
      }

      if (outputBitmap && *outputBitmap)
      {
        outputBitmap->recycle();
        captureBitmapRecycled = !m_crop;
      }
    }

    if (!captureBitmapRecycled && m_bitmap)
      m_bitmap.recycle();

    if (auto state = m_state.lock())
    {
      if (copyResult == PIXEL_COPY_ERROR_SOURCE_NO_DATA)
        RetryCapture(state);
      else
      {
        const size_t size = pixels ? pixelBytes : 0;
        CompleteCapture(state, std::move(pixels), size);
      }
    }
    m_keepAlive.reset();
  }

  void retainUntilCallback(const std::shared_ptr<CVideoViewPixelCopyListener>& listener)
  {
    m_keepAlive = listener;
  }

private:
  std::weak_ptr<CJNIXBMCVideoViewCaptureState> m_state;
  std::shared_ptr<CVideoViewPixelCopyListener> m_keepAlive;
  CJNIBitmap m_bitmap;
  bool m_crop;
  int m_left;
  int m_top;
  int m_sourceWidth;
  int m_sourceHeight;
  int m_width;
  int m_height;
};
} // namespace
} // namespace jni

static std::string s_className = std::string(CCompileInfo::GetClass()) + "/XBMCVideoView";

void CJNIXBMCVideoView::RegisterNatives(JNIEnv* env)
{
  jclass cClass = env->FindClass(s_className.c_str());
  if(cClass)
  {
    JNINativeMethod methods[] = {
        {"_surfaceChanged", "(Landroid/view/SurfaceHolder;III)V",
         (void*)&CJNIXBMCVideoView::_surfaceChanged},
        {"_surfaceCreated", "(Landroid/view/SurfaceHolder;)V",
         (void*)&CJNIXBMCVideoView::_surfaceCreated},
        {"_surfaceDestroyed", "(Landroid/view/SurfaceHolder;)V",
         (void*)&CJNIXBMCVideoView::_surfaceDestroyed},
        {"_requestCapture", "(IIJ)V", (void*)&CJNIXBMCVideoView::_requestCapture}};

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

void CJNIXBMCVideoView::_requestCapture(
    JNIEnv* env, jobject thiz, jint width, jint height, jlong generation)
{
  (void)env;

  const auto inst = FindInstance(thiz);
  if (inst)
    inst->startCapture(width, height, static_cast<uint32_t>(generation));
}

void CJNIXBMCVideoView::surfaceChanged(CJNISurfaceHolder holder, int format, int width, int height)
{
  if (m_callback)
    m_callback->surfaceChanged(holder, format, width, height);
}

void CJNIXBMCVideoView::surfaceCreated(CJNISurfaceHolder holder)
{
  if (m_callback)
    m_callback->surfaceCreated(holder);
  m_surfaceCreated.Set();
}

void CJNIXBMCVideoView::surfaceDestroyed(CJNISurfaceHolder holder)
{
  m_surfaceCreated.Reset();
  std::shared_ptr<CJNIXBMCVideoViewCaptureState> state;
  {
    std::lock_guard lock(m_captureMutex);
    state = m_captureState;
  }
  if (state)
    CompleteCapture(state);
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
    std::lock_guard lock(g_videoViewInstanceMutex);
    remove_instance(this);
  }
  call_method<void>(m_object,
                    "release", "()V");
}

CJNISurface CJNIXBMCVideoView::getSurface()
{
  return call_method<jhobject>(m_object,
                               "getSurface", "()Landroid/view/Surface;");
}

CJNIXBMCVideoView::CaptureRequestStatus CJNIXBMCVideoView::requestCapture(int width,
                                                                          int height,
                                                                          uint32_t& generation)
{
  if (CJNIBuild::SDK_INT < 24)
    return CaptureRequestStatus::UnsupportedApi;
  if (width <= 0 || height <= 0)
    return CaptureRequestStatus::InvalidDimensions;

  const uint64_t pixelCount = static_cast<uint64_t>(width) * height;
  if (pixelCount > MAX_CAPTURE_WORKING_SET_BYTES / BYTES_PER_CAPTURE_PIXEL)
    return CaptureRequestStatus::TooLarge;

  const bool viewCreated = isCreated();
  if (ClearCaptureException(xbmc_jnienv(), "failed to check video view state") || !viewCreated)
    return CaptureRequestStatus::ViewNotCreated;

  CJNISurface surface = getSurface();
  const bool surfaceValid = surface.get_raw() && surface.isValid();
  if (ClearCaptureException(xbmc_jnienv(), "failed to check video surface state") || !surfaceValid)
    return CaptureRequestStatus::InvalidSurface;

  std::shared_ptr<CJNIXBMCVideoViewCaptureState> state;
  try
  {
    state = std::make_shared<CJNIXBMCVideoViewCaptureState>();
  }
  catch (const std::bad_alloc&)
  {
    return CaptureRequestStatus::AllocationFailed;
  }
  {
    std::lock_guard lock(m_captureMutex);
    if (m_captureState)
    {
      std::lock_guard stateLock(m_captureState->mutex);
      if (m_captureState->pending)
        return CaptureRequestStatus::AlreadyPending;
    }
    state->generation = ++m_nextCaptureGeneration;
    generation = state->generation;
    m_captureState = state;
  }

  call_method<void>(m_object, "requestCaptureOnUiThread", "(IIJ)V", width, height,
                    static_cast<jlong>(state->generation));
  if (ClearCaptureException(xbmc_jnienv(), "failed to schedule PixelCopy request"))
    CompleteCapture(state);
  return CaptureRequestStatus::Accepted;
}

void CJNIXBMCVideoView::cancelCapture(uint32_t generation)
{
  std::lock_guard lock(m_captureMutex);
  const auto state = m_captureState;
  if (!state || state->generation != generation)
    return;

  {
    std::lock_guard stateLock(state->mutex);
    state->pending = false;
    state->ready = false;
    state->pixels.reset();
    state->size = 0;
  }
  m_captureState.reset();
}

void CJNIXBMCVideoView::retryCapture(int width, int height, uint32_t generation)
{
  std::shared_ptr<CJNIXBMCVideoViewCaptureState> state;
  {
    std::lock_guard lock(m_captureMutex);
    state = m_captureState;
  }
  if (!state || state->generation != generation)
    return;
  {
    std::lock_guard lock(state->mutex);
    if (!state->pending)
      return;
    state->retryRequested = false;
  }

  call_method<void>(m_object, "requestCaptureOnUiThread", "(IIJ)V", width, height,
                    static_cast<jlong>(generation));
  if (ClearCaptureException(xbmc_jnienv(), "failed to reschedule PixelCopy request"))
    CompleteCapture(state);
}

void CJNIXBMCVideoView::startCapture(int width, int height, uint32_t generation)
{
  std::shared_ptr<CJNIXBMCVideoViewCaptureState> state;
  {
    std::lock_guard lock(m_captureMutex);
    state = m_captureState;
  }
  if (!state || state->generation != generation)
    return;
  {
    std::lock_guard lock(state->mutex);
    if (!state->pending)
      return;
  }
  CJNISurface surface;
  bool surfaceValid = false;
  if (isCreated())
  {
    surface = getSurface();
    surfaceValid = surface.get_raw() && surface.isValid();
  }
  if (ClearCaptureException(xbmc_jnienv(), "failed to check video surface state") || !surfaceValid)
  {
    CompleteCapture(state);
    return;
  }
  jhobject surfaceObject = surface.get_raw();
  surfaceObject.setGlobal();
  CJNISurface workerSurface(surfaceObject);

  const uint64_t pixelCount = static_cast<uint64_t>(width) * height;
  CJNIRect sourceRect;
  if (ClearCaptureException(xbmc_jnienv(), "failed to create the visible rectangle"))
  {
    CompleteCapture(state);
    return;
  }

  const bool visible = call_method<jboolean>(m_object, "getLocalVisibleRect",
                                             "(Landroid/graphics/Rect;)Z", sourceRect.get_raw());
  if (ClearCaptureException(xbmc_jnienv(), "failed to get the visible video rectangle") ||
      !visible || sourceRect.width() <= 0 || sourceRect.height() <= 0)
  {
    CompleteCapture(state);
    return;
  }

  const int bitmapWidth = call_method<jint>(m_object, "getWidth", "()I");
  const int bitmapHeight = call_method<jint>(m_object, "getHeight", "()I");
  if (ClearCaptureException(xbmc_jnienv(), "failed to get video view dimensions") ||
      bitmapWidth <= 0 || bitmapHeight <= 0)
  {
    CompleteCapture(state);
    return;
  }

  {
    const uint64_t sourcePixelCount = static_cast<uint64_t>(bitmapWidth) * bitmapHeight;
    const uint64_t captureBytes = pixelCount * BYTES_PER_CAPTURE_PIXEL;
    if (sourcePixelCount > (MAX_CAPTURE_WORKING_SET_BYTES - captureBytes) / 4)
    {
      CompleteCapture(state);
      return;
    }
  }

  CJNIBitmap bitmap = CJNIBitmap::createBitmap(bitmapWidth, bitmapHeight, CJNIBitmap::ARGB_8888);
  JNIEnv* env = xbmc_jnienv();
  const bool bitmapError = ClearCaptureException(env, "failed to allocate capture bitmap");
  if (!bitmap || bitmapError)
  {
    CompleteCapture(state);
    return;
  }
  jhobject bitmapObject = bitmap.get_raw();
  bitmapObject.setGlobal();
  CJNIBitmap callbackBitmap(bitmapObject);

  std::shared_ptr<CVideoViewPixelCopyListener> listener;
  try
  {
    CJNIClassLoader loader = CJNIContext::getClassLoader();
    listener = std::make_shared<CVideoViewPixelCopyListener>(
        loader, state, callbackBitmap, true, sourceRect.getLeft(), sourceRect.getTop(),
        sourceRect.width(), sourceRect.height(), width, height);
  }
  catch (const std::bad_alloc&)
  {
    bitmap.recycle();
    CompleteCapture(state);
    return;
  }
  const bool listenerError = ClearCaptureException(env, "failed to create PixelCopy callback");
  if (!*listener || listenerError)
  {
    bitmap.recycle();
    CompleteCapture(state);
    return;
  }
  {
    std::lock_guard lock(m_captureMutex);
    m_captureListener = listener;
  }

  const jhobject looper =
      call_static_method<jhobject>("android/os/Looper", "getMainLooper", "()Landroid/os/Looper;");
  jhobject handler =
      new_object("android/os/Handler", "<init>", "(Landroid/os/Looper;)V", looper);
  const bool handlerError = ClearCaptureException(env, "failed to create capture callback handler");
  if (!looper || !handler || handlerError)
  {
    listener->onPixelCopyFinished(-1);
    return;
  }
  handler.setGlobal();

  listener->retainUntilCallback(listener);
  try
  {
    std::thread worker([surface = std::move(workerSurface),
                        bitmap = std::move(callbackBitmap), listener, handler]
    {
      CJNIPixelCopy::request(surface, bitmap, *listener, handler);
      if (ClearCaptureException(xbmc_jnienv(), "PixelCopy request failed"))
        listener->onPixelCopyFinished(-1);
    });
    worker.detach();
  }
  catch (const std::system_error&)
  {
    listener->onPixelCopyFinished(-1);
  }
  catch (const std::bad_alloc&)
  {
    listener->onPixelCopyFinished(-1);
  }
}

CJNIXBMCVideoView::CapturePollStatus CJNIXBMCVideoView::takeCapturePixels(
    std::unique_ptr<uint8_t[]>& pixels,
    size_t& size,
    std::chrono::steady_clock::time_point& completedAt)
{
  std::lock_guard lock(m_captureMutex);
  if (!m_captureState)
    return CapturePollStatus::Pending;

  std::lock_guard stateLock(m_captureState->mutex);
  if (m_captureState->retryRequested)
    return CapturePollStatus::Retry;
  if (!m_captureState->ready)
    return CapturePollStatus::Pending;

  pixels = std::move(m_captureState->pixels);
  size = m_captureState->size;
  completedAt = m_captureState->completedAt;
  m_captureState->ready = false;
  return CapturePollStatus::Ready;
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

