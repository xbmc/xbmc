/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/IWebBackend.h"

#include <optional>
#include <string>

#include <jni.h>

namespace jni
{

/*!
 * Web views in XBMCWebView, a WebView in a window of its own above Kodi's surfaces, with Kodi's
 * GUI in the top layer above it. The views live on a thread of their own, and call the observer
 * on that thread and on the WebView's.
 */
class CJNIXBMCWebView : public KODI::WEB::IWebBackend
{
public:
  static void RegisterNatives(JNIEnv* env);

  bool Start(KODI::WEB::IWebBackendObserver& observer) override;
  void Stop() override;
  bool HasCapability(KODI::WEB::WebCapability capability) const override;
  KODI::WINDOWING::PageSource GetPageSource() const override;
  std::string GetEngineProduct() const override;
  std::string GetOwnedSchemeUrl(const std::string& scheme, const std::string& path) const override;
  void PrepareEngine(CEvent* cancel) override;
  void AwaitEngine(CEvent& cancel) override {}
  void OpenView(KODI::WEB::WebViewId view, const KODI::WEB::WebViewSetup& setup) override;
  void CloseView(KODI::WEB::WebViewId view) override;
  void SetViewVisible(KODI::WEB::WebViewId view,
                      std::shared_ptr<KODI::WINDOWING::IPageLayer> layer) override;
  void SetViewPointerArea(KODI::WEB::WebViewId view, const std::optional<CRect>& area) override;
  bool GetViewSize(KODI::WEB::WebViewId view, float& width, float& height) const override;
  void LoadUrl(KODI::WEB::WebViewId view, const std::string& url) override;
  void Navigate(KODI::WEB::WebViewId view, KODI::WEB::WebNavigation navigation) override;
  void RunScript(KODI::WEB::WebViewId view, const std::string& script) override;
  void SendKey(KODI::WEB::WebViewId view, KODI::WEB::WebRemoteKey key, bool down) override;
  void AnswerPageRequest(KODI::WEB::WebViewId view,
                         KODI::WEB::WebRequestId request,
                         const std::string& answer) override;
  void AnswerDocumentRequest(KODI::WEB::WebViewId view,
                             KODI::WEB::WebRequestId request,
                             const std::optional<KODI::WEB::WebDocument>& document) override;
  void AnswerResourceRequest(KODI::WEB::WebViewId view,
                             KODI::WEB::WebRequestId request,
                             const std::optional<KODI::WEB::WebResource>& resource) override;
  void ClearStorage(const std::string& profile) override;
  void SetContentFilterList(const std::string& name, const std::string& file) override;
  void SetCdmDirectory(const std::string& directory) override {}
  void SetViewVideoLayer(KODI::WEB::WebViewId view, bool granted) override {}

private:
  static void _viewCreated(JNIEnv* env, jclass clazz, jint view);
  static void _viewUnavailable(JNIEnv* env, jclass clazz, jint view, jstring reason);
  static void _viewClosed(JNIEnv* env, jclass clazz, jint view);
  static void _viewExit(JNIEnv* env, jclass clazz, jint view);
  static void _newDocument(JNIEnv* env, jclass clazz, jint view, jstring url);
  static void _url(JNIEnv* env, jclass clazz, jint view, jstring url);
  static void _title(JNIEnv* env, jclass clazz, jint view, jbyteArray title);
  static void _history(
      JNIEnv* env, jclass clazz, jint view, jboolean canGoBack, jboolean canGoForward);
  static jbyteArray _pageRequest(JNIEnv* env, jclass clazz, jint view, jbyteArray body);
  static jobjectArray _documentRequest(
      JNIEnv* env, jclass clazz, jint view, jstring url, jstring cookies);
  static jobjectArray _resourceRequest(JNIEnv* env, jclass clazz, jint view, jstring url);
  static jint _key(JNIEnv* env,
                   jclass clazz,
                   jint view,
                   jint keyCode,
                   jint metaState,
                   jboolean down,
                   jboolean repeat);
  static void _keyHeld(JNIEnv* env, jclass clazz, jint view);
  static void _input(JNIEnv* env, jclass clazz, jint view);
  static void _mediaReport(JNIEnv* env, jclass clazz, jint view, jstring report);
  static jboolean _blocks(JNIEnv* env,
                          jclass clazz,
                          jint view,
                          jstring url,
                          jstring topUrl,
                          jboolean mainFrame,
                          jstring method,
                          jstring accept,
                          jboolean range,
                          jboolean ping);
  static jstring _hiddenStyle(
      JNIEnv* env, jclass clazz, jint view, jstring url, jstring topUrl, jboolean mainFrame);
  static jint _keyHoldTime(JNIEnv* env, jclass clazz);
  static jboolean _selectsLikeEnter(JNIEnv* env, jclass clazz, jint keyCode);
  static void _forwardKey(JNIEnv* env, jclass clazz, jint keyCode, jint metaState, jboolean up);
  static void _setTopLayerSurface(JNIEnv* env, jclass clazz, jobject surface);
  static void _storageCleared(JNIEnv* env, jclass clazz, jstring storageProfile);
  static void _log(JNIEnv* env, jclass clazz, jstring message);
};

} // namespace jni
