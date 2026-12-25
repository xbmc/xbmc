/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JNIXBMCPageLayer.h"

#include "CompileInfo.h"
#include "ServiceBroker.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/PageLayer.h"
#include "windowing/android/WinSystemAndroid.h"

#include "platform/android/activity/AndroidKey.h"
#include "platform/android/activity/XBMCApp.h"

#include <string>

#include <android/native_window_jni.h>
#include <androidjni/Context.h>
#include <androidjni/jutils-details.hpp>

using namespace jni;
using KODI::WINDOWING::IPageLayerInput;

namespace
{
const std::string s_className = std::string(CCompileInfo::GetClass()) + "/XBMCPageLayer";

jhclass LayerClass()
{
  std::string dotted = s_className;
  StringUtils::Replace(dotted, '/', '.');
  return CJNIContext::getClassLoader().loadClass(dotted);
}

IPageLayerInput& InputOf(jlong input)
{
  return *reinterpret_cast<IPageLayerInput*>(input);
}
} // unnamed namespace

void CJNIXBMCPageLayer::RegisterNatives(JNIEnv* env)
{
  jclass cClass = env->FindClass(s_className.c_str());
  if (cClass)
  {
    JNINativeMethod methods[] = {
        {"_key", "(JLandroid/view/KeyEvent;)Z", (void*)&_key},
        {"_pointer", "(JLandroid/view/MotionEvent;)Z", (void*)&_pointer},
        {"_takesPointer", "(J)Z", (void*)&_takesPointer},
        {"_keyToKodi", "(IIIZ)V", (void*)&_keyToKodi},
        {"_setTopLayerSurface", "(Landroid/view/Surface;)V", (void*)&_setTopLayerSurface},
        {"_log", "(Ljava/lang/String;)V", (void*)&_log},
    };
    env->RegisterNatives(cClass, methods, sizeof(methods) / sizeof(methods[0]));
  }
}

CJNIXBMCPageLayer::CJNIXBMCPageLayer(const jhobject& object) : m_object(object)
{
  m_object.setGlobal();
}

CJNIXBMCPageLayer CJNIXBMCPageLayer::Create()
{
  const std::string signature = "()L" + s_className + ";";
  return CJNIXBMCPageLayer(
      call_static_method<jhobject>(xbmc_jnienv(), LayerClass(), "create", signature.c_str()));
}

void CJNIXBMCPageLayer::setView(jobject view, IPageLayerInput* input)
{
  call_method<void>(m_object, "setView", "(Landroid/view/View;J)V", view,
                    reinterpret_cast<jlong>(input));
}

void CJNIXBMCPageLayer::place(float left, float top, float width, float height)
{
  call_method<void>(m_object, "place", "(FFFF)V", static_cast<jfloat>(left),
                    static_cast<jfloat>(top), static_cast<jfloat>(width),
                    static_cast<jfloat>(height));
}

void CJNIXBMCPageLayer::setVisible(bool visible)
{
  call_method<void>(m_object, "setVisible", "(Z)V", static_cast<jboolean>(visible));
}

void CJNIXBMCPageLayer::release()
{
  call_method<void>(m_object, "release", "()V");
}

jboolean CJNIXBMCPageLayer::_key(JNIEnv* env, jclass clazz, jlong input, jobject event)
{
  return InputOf(input).OnKey(event) ? JNI_TRUE : JNI_FALSE;
}

jboolean CJNIXBMCPageLayer::_pointer(JNIEnv* env, jclass clazz, jlong input, jobject event)
{
  return InputOf(input).OnPointer(event) ? JNI_TRUE : JNI_FALSE;
}

jboolean CJNIXBMCPageLayer::_takesPointer(JNIEnv* env, jclass clazz, jlong input)
{
  return InputOf(input).TakesPointer() ? JNI_TRUE : JNI_FALSE;
}

void CJNIXBMCPageLayer::_keyToKodi(
    JNIEnv* env, jclass clazz, jint keyCode, jint metaState, jint unicode, jboolean up)
{
  const auto kodi = CXBMCApp::LockRunningKodi();
  if (!kodi)
    return;

  const CXBMCApp::CUiThreadWaits waits;
  // The layer's window gets the media keys itself, also during playback.
  CAndroidKey::XBMC_Key(keyCode, CAndroidKey::TranslateKeyCode(keyCode, true),
                        CAndroidKey::TranslateMetaState(metaState), static_cast<uint16_t>(unicode),
                        up == JNI_TRUE);
}

void CJNIXBMCPageLayer::_setTopLayerSurface(JNIEnv* env, jclass clazz, jobject surface)
{
  // A layer that goes after Kodi stopped goes while Kodi takes its window system down
  const auto kodi = CXBMCApp::LockRunningKodi();
  if (!kodi)
    return;

  const CXBMCApp::CUiThreadWaits waits;
  auto* winSystem = dynamic_cast<CWinSystemAndroid*>(CServiceBroker::GetWinSystem());
  if (winSystem)
    winSystem->SetTopLayerSurface(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
}

void CJNIXBMCPageLayer::_log(JNIEnv* env, jclass clazz, jstring message)
{
  CLog::Log(LOGINFO, "CJNIXBMCPageLayer: {}", jcast<std::string>(jhstring::fromJNI(message)));
}
