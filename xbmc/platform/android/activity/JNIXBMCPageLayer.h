/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <androidjni/jutils.hpp>
#include <jni.h>

namespace KODI::WINDOWING
{
class IPageLayerInput;
}

namespace jni
{

/*!
 * An XBMCPageLayer, the window of a page layer, which lives on the UI thread. Its methods may be
 * called on any thread and never wait for the UI thread; called there, they take effect before
 * they return.
 */
class CJNIXBMCPageLayer
{
public:
  static void RegisterNatives(JNIEnv* env);

  //! A new layer, or none if Java makes none.
  static CJNIXBMCPageLayer Create();

  explicit operator bool() const { return static_cast<bool>(m_object); }

  //! The view of the page with its input, or none with nullptr.
  void setView(jobject view, KODI::WINDOWING::IPageLayerInput* input);
  //! Where the page goes, in fractions of the screen from its top left.
  void place(float left, float top, float width, float height);
  void setVisible(bool visible);
  void release();

private:
  explicit CJNIXBMCPageLayer(const jhobject& object);

  static jboolean _key(JNIEnv* env, jclass clazz, jlong input, jobject event);
  static jboolean _pointer(JNIEnv* env, jclass clazz, jlong input, jobject event);
  static jboolean _takesPointer(JNIEnv* env, jclass clazz, jlong input);
  static void _keyToKodi(
      JNIEnv* env, jclass clazz, jint keyCode, jint metaState, jint unicode, jboolean up);
  static void _setTopLayerSurface(JNIEnv* env, jclass clazz, jobject surface);
  static void _log(JNIEnv* env, jclass clazz, jstring message);

  jhobject m_object;
};

} // namespace jni
