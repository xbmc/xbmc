/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JNIXBMCVideoViewPixelCopyFinishedListener.h"

#include "CompileInfo.h"
#include "utils/log.h"

#include <list>
#include <mutex>

#include <androidjni/ClassLoader.h>
#include <androidjni/jutils-details.hpp>

using namespace jni;

namespace
{
const std::string CLASS_NAME =
    std::string(CCompileInfo::GetClass()) + "/interfaces/XBMCPixelCopyOnPixelCopyFinishedListener";

struct ListenerEntry
{
  jhobject object;
  CJNIXBMCVideoViewPixelCopyFinishedListener* instance;
  std::weak_ptr<CJNIXBMCVideoViewPixelCopyFinishedListener> listener;
};

std::mutex g_listenerMutex;
std::list<ListenerEntry> g_listeners;

void RemoveListener(CJNIXBMCVideoViewPixelCopyFinishedListener* listener)
{
  std::lock_guard<std::mutex> lock(g_listenerMutex);
  for (auto it = g_listeners.begin(); it != g_listeners.end(); ++it)
  {
    if (it->instance == listener)
    {
      g_listeners.erase(it);
      return;
    }
  }
}

std::shared_ptr<CJNIXBMCVideoViewPixelCopyFinishedListener> FindListener(const jobject& object)
{
  std::lock_guard<std::mutex> lock(g_listenerMutex);
  for (const auto& entry : g_listeners)
  {
    if (entry.object == object)
      return entry.listener.lock();
  }
  return {};
}
} // namespace

CJNIXBMCVideoViewPixelCopyFinishedListener::CJNIXBMCVideoViewPixelCopyFinishedListener(
    CJNIClassLoader& loader)
  : CJNIBase(CLASS_NAME)
{
  const jhclass clazz = loader.loadClass(GetDotClassName());
  JNIEnv* env = xbmc_jnienv();
  if (!clazz || env->ExceptionCheck())
    return;

  JNINativeMethod methods[] = {
      {"_onPixelCopyFinished", "(I)V", reinterpret_cast<void*>(&_onPixelCopyFinished)}};

  const jint result = env->RegisterNatives(clazz, methods, sizeof(methods) / sizeof(methods[0]));
  if (result != JNI_OK || env->ExceptionCheck())
  {
    CLog::Log(LOGERROR, "Cannot register natives to XBMCPixelCopyOnPixelCopyFinishedListener");
    return;
  }

  m_object = new_object(clazz);
  m_object.setGlobal();
}

CJNIXBMCVideoViewPixelCopyFinishedListener::~CJNIXBMCVideoViewPixelCopyFinishedListener()
{
  RemoveListener(this);
}

void CJNIXBMCVideoViewPixelCopyFinishedListener::registerInstance(
    const std::shared_ptr<CJNIXBMCVideoViewPixelCopyFinishedListener>& instance)
{
  std::lock_guard<std::mutex> lock(g_listenerMutex);
  g_listeners.push_back({m_object, this, instance});
}

void CJNIXBMCVideoViewPixelCopyFinishedListener::_onPixelCopyFinished(JNIEnv* env,
                                                                      jobject thiz,
                                                                      jint copyResult)
{
  (void)env;

  const auto instance = FindListener(thiz);
  if (instance)
    instance->onPixelCopyFinished(copyResult);
}
