/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JNIXBMCWebView.h"

#include "CompileInfo.h"
#include "ServiceBroker.h"
#include "input/keyboard/KeyboardTypes.h"
#include "threads/CriticalSection.h"
#include "threads/SharedSection.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "web/WebKeyRouter.h"
#include "web/WebMediaReports.h"
#include "web/WebRemoteKeys.h"
#include "web/filters/ContentFilterViews.h"
#include "web/filters/ContentRuleMatcher.h"
#include "windowing/GraphicContext.h"
#include "windowing/PageLayer.h"
#include "windowing/WinSystem.h"

#include "platform/android/activity/AndroidKey.h"
#include "platform/android/activity/XBMCApp.h"

#include <atomic>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string_view>
#include <utility>
#include <vector>

#include <android/input.h>
#include <android/keycodes.h>
#include <androidjni/Context.h>
#include <androidjni/MediaDrm.h>
#include <androidjni/UUID.h>
#include <androidjni/jutils-details.hpp>

using namespace jni;
using namespace KODI::WEB;
using KODI::WINDOWING::IPageLayer;
using KODI::WINDOWING::NativeViewKind;

namespace
{
const std::string s_className = std::string(CCompileInfo::GetClass()) + "/XBMCWebView";
constexpr const char* ENGINE_PRODUCT = "AppleWebKit/537.36 (KHTML, like Gecko)";
// Chromium counts a page of a scheme of its client as insecure and keeps encrypted media from it.
// The host androidx.webkit's WebViewAssetLoader uses never reaches the network.
constexpr const char* OWNED_SCHEME_HOST = "appassets.androidplatform.net";

// The WebView offers pages the platform's Widevine only.
constexpr int64_t WIDEVINE_UUID_MSB = static_cast<int64_t>(0xEDEF8BA979D64ACEULL);
constexpr int64_t WIDEVINE_UUID_LSB = static_cast<int64_t>(0xA3C827DCD51D21EDULL);

/*!
 * Answers to requests the views wait for. Once closed, every request is answered with nothing.
 */
template<typename T>
class CPendingAnswers
{
public:
  std::optional<std::future<T>> Add(WebViewId view, WebRequestId request)
  {
    std::unique_lock lock(m_section);
    if (m_closed)
      return {};
    return m_promises[{view, request}].get_future();
  }

  void Answer(WebViewId view, WebRequestId request, T answer)
  {
    std::unique_lock lock(m_section);
    const auto it = m_promises.find({view, request});
    if (it == m_promises.end())
      return;
    it->second.set_value(std::move(answer));
    m_promises.erase(it);
  }

  void Open()
  {
    std::unique_lock lock(m_section);
    m_closed = false;
  }

  void Close()
  {
    std::unique_lock lock(m_section);
    m_closed = true;
    for (auto& [key, promise] : m_promises)
      promise.set_value(T{});
    m_promises.clear();
  }

private:
  CCriticalSection m_section;
  bool m_closed{true};
  std::map<std::pair<WebViewId, WebRequestId>, std::promise<T>> m_promises;
};

//! The input of a view's page in the window of its page layer, which goes to its XBMCWebView.
class CViewInput : public KODI::WINDOWING::IPageLayerInput
{
public:
  explicit CViewInput(jobject view) : m_view(jhobject::fromJNI(view)) { m_view.setGlobal(); }

  jobject View() const { return m_view.get(); }

  bool OnKey(const void* nativeEvent) override
  {
    return call_method<jboolean>(m_view, "takeKey", "(Landroid/view/KeyEvent;)Z",
                                 ToObject(nativeEvent)) == JNI_TRUE;
  }

  bool OnPointer(const void* nativeEvent) override
  {
    return call_method<jboolean>(m_view, "takePointerEvent", "(Landroid/view/MotionEvent;)Z",
                                 ToObject(nativeEvent)) == JNI_TRUE;
  }

  bool TakesPointer() const override
  {
    return call_method<jboolean>(m_view, "takesPointer", "()Z") == JNI_TRUE;
  }

private:
  static jobject ToObject(const void* event)
  {
    return static_cast<jobject>(const_cast<void*>(event));
  }

  jhobject m_view;
};

//! A view on the UI thread: its input, and the page layer it is in.
struct ShownView
{
  std::unique_ptr<CViewInput> input;
  std::shared_ptr<IPageLayer> layer;
};

/*!
 * What the backend shares with the views, whose calls arrive through static methods.
 */
class CWebViewState
{
public:
  void Start(IWebBackendObserver& observer)
  {
    m_pages.Open();
    m_documents.Open();
    m_resources.Open();
    std::unique_lock lock(m_observerSection);
    m_observer = &observer;
  }

  //! No request waits for an answer any more; the views close after Stop() on the UI thread.
  void CloseRequests()
  {
    m_pages.Close();
    m_documents.Close();
    m_resources.Close();
  }

  void Stop()
  {
    {
      std::unique_lock lock(m_observerSection);
      m_observer = nullptr;
    }
    std::unique_lock lock(m_viewSection);
    m_openViews.clear();
    m_media.clear();
    m_viewLayers.clear();
    m_filters.RemoveViews();
    CXBMCApp::Get().SetIgnoreAudioFocusLoss(false);
  }

  template<typename Call>
  void Notify(Call&& call)
  {
    std::shared_lock lock(m_observerSection);
    if (m_observer)
      call(*m_observer);
  }

  template<typename T, typename Ask>
  T Request(CPendingAnswers<T>& pending, WebViewId view, Ask&& ask)
  {
    const WebRequestId request = ++m_lastRequest;
    auto answer = pending.Add(view, request);
    if (!answer)
      return {};

    {
      std::shared_lock lock(m_observerSection);
      if (m_observer)
        ask(*m_observer, request);
      else
        pending.Answer(view, request, T{});
    }
    return answer->get();
  }

  WebKeyTarget Key(WebViewId view, const WebKey& key, bool down, bool repeat)
  {
    std::shared_lock lock(m_observerSection);
    return m_observer ? m_observer->OnViewKey(view, key, down, repeat) : WebKeyTarget::KODI;
  }

  void SetViewOpen(WebViewId view, bool open)
  {
    std::unique_lock lock(m_viewSection);
    if (open)
      m_openViews.insert(view);
    else
    {
      m_openViews.erase(view);
      m_media.erase(view);
    }
    // Media playing in a view takes the audio focus. The view is part of Kodi's own playback.
    CXBMCApp::Get().SetIgnoreAudioFocusLoss(!m_openViews.empty());
  }

  bool IsViewOpen(WebViewId view) const
  {
    std::unique_lock lock(m_viewSection);
    return m_openViews.contains(view);
  }

  //! The page layer Kodi shows the view in, nullptr while it hides the view.
  void SetViewLayer(WebViewId view, std::shared_ptr<IPageLayer> layer)
  {
    std::unique_lock lock(m_viewSection);
    if (layer)
      m_viewLayers[view] = std::move(layer);
    else
      m_viewLayers.erase(view);
  }

  //! UI thread: the view goes into the layer Kodi shows it in, and into the same one again once
  //! its input changed.
  void HandOver(WebViewId view, jobject webView)
  {
    std::shared_ptr<IPageLayer> layer;
    {
      std::unique_lock lock(m_viewSection);
      const auto it = m_viewLayers.find(view);
      if (it != m_viewLayers.end())
        layer = it->second;
    }

    ShownView& shown = m_shownViews[view];
    if (!shown.input)
      shown.input = std::make_unique<CViewInput>(webView);
    if (shown.layer && shown.layer != layer)
      shown.layer->SetNativeView(NativeViewKind::ANDROID_VIEW, nullptr, nullptr);
    shown.layer = std::move(layer);
    if (shown.layer)
      shown.layer->SetNativeView(NativeViewKind::ANDROID_VIEW, shown.input->View(),
                                 shown.input.get());
  }

  //! UI thread: the layer lets go of the view, so that its input can go.
  void ViewDestroyed(WebViewId view)
  {
    const auto it = m_shownViews.find(view);
    if (it == m_shownViews.end())
      return;
    if (it->second.layer)
      it->second.layer->SetNativeView(NativeViewKind::ANDROID_VIEW, nullptr, nullptr);
    m_shownViews.erase(it);
  }

  //! The view's media state if the report changed it.
  std::optional<WebMediaState> TakeMediaReport(WebViewId view, std::string_view report)
  {
    std::unique_lock lock(m_viewSection);
    if (!m_openViews.contains(view))
      return {};
    CWebMediaReports& media = m_media[view];
    if (!media.Take(report))
      return {};
    return media.State();
  }

  CPendingAnswers<std::string> m_pages;
  CPendingAnswers<std::optional<WebDocument>> m_documents;
  CPendingAnswers<std::optional<WebResource>> m_resources;
  //! The WebView has no content blocker of its own: its requests are matched here.
  CContentFilterViews m_filters;

private:
  CSharedSection m_observerSection;
  IWebBackendObserver* m_observer{nullptr};
  std::atomic<WebRequestId> m_lastRequest{0};
  mutable CCriticalSection m_viewSection;
  std::set<WebViewId> m_openViews;
  std::map<WebViewId, CWebMediaReports> m_media;
  std::map<WebViewId, std::shared_ptr<IPageLayer>> m_viewLayers;
  std::map<WebViewId, ShownView> m_shownViews; // UI thread only
};

CWebViewState& State()
{
  static CWebViewState state;
  return state;
}

jhclass ViewClass()
{
  std::string dotted = s_className;
  StringUtils::Replace(dotted, '/', '.');
  return CJNIContext::getClassLoader().loadClass(dotted);
}

template<typename... Args>
void CallView(const char* name, const char* signature, Args&&... args)
{
  call_static_method<void>(xbmc_jnienv(), ViewClass(), name, signature,
                           std::forward<Args>(args)...);
}

// The window of a view gets the media keys itself, also during playback.
XBMCKey TranslateKeyCode(jint keyCode)
{
  return static_cast<XBMCKey>(CAndroidKey::TranslateKeyCode(keyCode, true));
}

XBMC_keysym KeysymFor(jint keyCode, jint metaState)
{
  XBMC_keysym keysym = {};
  keysym.scancode = keyCode;
  keysym.sym = TranslateKeyCode(keyCode);
  keysym.mod = static_cast<XBMCMod>(CAndroidKey::TranslateMetaState(metaState));
  return keysym;
}

int32_t KeyCodeOf(WebRemoteKey key)
{
  switch (key)
  {
    case WebRemoteKey::LEFT:
      return AKEYCODE_DPAD_LEFT;
    case WebRemoteKey::RIGHT:
      return AKEYCODE_DPAD_RIGHT;
    case WebRemoteKey::UP:
      return AKEYCODE_DPAD_UP;
    case WebRemoteKey::DOWN:
      return AKEYCODE_DPAD_DOWN;
    case WebRemoteKey::ENTER:
      return AKEYCODE_ENTER;
    case WebRemoteKey::BACK:
      return AKEYCODE_BACK;
    case WebRemoteKey::PAGE_UP:
      return AKEYCODE_PAGE_UP;
    case WebRemoteKey::PAGE_DOWN:
      return AKEYCODE_PAGE_DOWN;
    case WebRemoteKey::DIGIT_0:
    case WebRemoteKey::DIGIT_1:
    case WebRemoteKey::DIGIT_2:
    case WebRemoteKey::DIGIT_3:
    case WebRemoteKey::DIGIT_4:
    case WebRemoteKey::DIGIT_5:
    case WebRemoteKey::DIGIT_6:
    case WebRemoteKey::DIGIT_7:
    case WebRemoteKey::DIGIT_8:
    case WebRemoteKey::DIGIT_9:
      return AKEYCODE_0 + static_cast<int32_t>(key) - static_cast<int32_t>(WebRemoteKey::DIGIT_0);
    case WebRemoteKey::RED:
      return AKEYCODE_PROG_RED;
    case WebRemoteKey::GREEN:
      return AKEYCODE_PROG_GREEN;
    case WebRemoteKey::YELLOW:
      return AKEYCODE_PROG_YELLOW;
    case WebRemoteKey::BLUE:
      return AKEYCODE_PROG_BLUE;
    case WebRemoteKey::PLAY:
      return AKEYCODE_MEDIA_PLAY;
    case WebRemoteKey::PAUSE:
      return AKEYCODE_MEDIA_PAUSE;
    case WebRemoteKey::PLAY_PAUSE:
      return AKEYCODE_MEDIA_PLAY_PAUSE;
    case WebRemoteKey::STOP:
      return AKEYCODE_MEDIA_STOP;
    case WebRemoteKey::FAST_FORWARD:
      return AKEYCODE_MEDIA_FAST_FORWARD;
    case WebRemoteKey::REWIND:
      return AKEYCODE_MEDIA_REWIND;
    case WebRemoteKey::NEXT:
      return AKEYCODE_MEDIA_NEXT;
    case WebRemoteKey::PREVIOUS:
      return AKEYCODE_MEDIA_PREVIOUS;
    case WebRemoteKey::CHANNEL_UP:
      return AKEYCODE_CHANNEL_UP;
    case WebRemoteKey::CHANNEL_DOWN:
      return AKEYCODE_CHANNEL_DOWN;
    case WebRemoteKey::INFO:
      return AKEYCODE_INFO;
  }
  return AKEYCODE_UNKNOWN;
}

std::string ToString(jstring text)
{
  return jcast<std::string>(jhstring::fromJNI(text));
}

// Scripts and page requests go over as bytes: a Java string made by JNI only takes modified
// UTF-8.
jhbyteArray ToBytes(const std::string& text)
{
  return jcast<jhbyteArray>(std::vector<char>(text.begin(), text.end()));
}

jbyteArray ToByteArray(JNIEnv* env, const std::string& text)
{
  if (text.empty())
    return nullptr;

  const jsize size = static_cast<jsize>(text.size());
  jbyteArray bytes = env->NewByteArray(size);
  if (bytes)
    env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(text.data()));
  return bytes;
}

jobjectArray ToStringArray(JNIEnv* env, const std::vector<std::string>& values)
{
  const jsize count = static_cast<jsize>(values.size());
  jobjectArray array = env->NewObjectArray(count, env->FindClass("java/lang/String"), nullptr);
  for (jsize i = 0; i < count; ++i)
  {
    jstring value = env->NewStringUTF(values[i].c_str());
    env->SetObjectArrayElement(array, i, value);
    env->DeleteLocalRef(value);
  }
  return array;
}

// The WebView keeps its profiles outside the Kodi profile.
std::string ProfileName(const std::string& storageProfile)
{
  return storageProfile.empty() ? std::string()
                                : StringUtils::ToHexadecimal(StorageProfileKey(storageProfile));
}

bool HasProfiles()
{
  return call_static_method<jboolean>(xbmc_jnienv(), ViewClass(), "hasStorageProfiles", "()Z");
}

std::string SetupJson(const WebViewSetup& setup)
{
  CVariant json(CVariant::VariantTypeObject);
  json["storageProfile"] = ProfileName(setup.storageProfile);
  json["userAgent"] = setup.userAgent;
  json["loadHeaders"] = CVariant(CVariant::VariantTypeArray);
  for (const auto& [name, value] : setup.loadHeaders)
  {
    CVariant header(CVariant::VariantTypeArray);
    header.push_back(name);
    header.push_back(value);
    json["loadHeaders"].push_back(header);
  }
  json["viewportWidth"] = setup.viewportWidth;
  json["viewportHeight"] = setup.viewportHeight;
  json["documentStartScripts"] = CVariant(CVariant::VariantTypeArray);
  for (const WebScript& script : setup.documentStartScripts)
  {
    CVariant entry(CVariant::VariantTypeObject);
    entry["source"] = script.source;
    entry["allFrames"] = script.allFrames;
    json["documentStartScripts"].push_back(entry);
  }
  json["transparent"] = setup.transparent;
  json["pageRequestPrompt"] = setup.pageRequestPrompt;
  json["ownedSchemes"] = CVariant(CVariant::VariantTypeArray);
  for (const std::string& scheme : setup.ownedSchemes)
    json["ownedSchemes"].push_back(scheme);
  json["ownedSchemeHost"] = OWNED_SCHEME_HOST;
  json["documentRequests"] = setup.documentRequests;
  json["encryptedMedia"] = setup.encryptedMedia;
  json["contentFilters"] = !setup.contentFilters.empty() || !setup.contentFilterLists.empty();
  json["mediaReportHandler"] = MEDIA_REPORT_HANDLER;
  json["mediaReportScript"] = MediaReportScript();
  json["uplink"] = setup.uplink;

  std::string text;
  CJSONVariantWriter::Write(json, text, true);
  return text;
}
} // unnamed namespace

void CJNIXBMCWebView::RegisterNatives(JNIEnv* env)
{
  jclass cClass = env->FindClass(s_className.c_str());
  if (cClass)
  {
    JNINativeMethod methods[] = {
        {"_viewCreated", "(I)V", (void*)&_viewCreated},
        {"_viewUnavailable", "(ILjava/lang/String;)V", (void*)&_viewUnavailable},
        {"_viewClosed", "(I)V", (void*)&_viewClosed},
        {"_viewExit", "(I)V", (void*)&_viewExit},
        {"_newDocument", "(ILjava/lang/String;)V", (void*)&_newDocument},
        {"_url", "(ILjava/lang/String;)V", (void*)&_url},
        {"_title", "(I[B)V", (void*)&_title},
        {"_history", "(IZZ)V", (void*)&_history},
        {"_pageRequest", "(I[B)[B", (void*)&_pageRequest},
        {"_documentRequest", "(ILjava/lang/String;Ljava/lang/String;)[Ljava/lang/Object;",
         (void*)&_documentRequest},
        {"_resourceRequest", "(ILjava/lang/String;)[Ljava/lang/Object;", (void*)&_resourceRequest},
        {"_key", "(IIIZZ)I", (void*)&_key},
        {"_keyHeld", "(I)V", (void*)&_keyHeld},
        {"_input", "(I)V", (void*)&_input},
        {"_mediaReport", "(ILjava/lang/String;)V", (void*)&_mediaReport},
        {"_blocks",
         "(ILjava/lang/String;Ljava/lang/String;ZLjava/lang/String;Ljava/lang/String;ZZ)Z",
         (void*)&_blocks},
        {"_hiddenStyle", "(ILjava/lang/String;Ljava/lang/String;Z)Ljava/lang/String;",
         (void*)&_hiddenStyle},
        {"_keyHoldTime", "()I", (void*)&_keyHoldTime},
        {"_selectsLikeEnter", "(I)Z", (void*)&_selectsLikeEnter},
        {"_handOver", "(ILandroid/view/View;)V", (void*)&_handOver},
        {"_viewDestroyed", "(I)V", (void*)&_viewDestroyed},
        {"_storageCleared", "(Ljava/lang/String;)V", (void*)&_storageCleared},
        {"_log", "(Ljava/lang/String;)V", (void*)&_log},
    };
    env->RegisterNatives(cClass, methods, sizeof(methods) / sizeof(methods[0]));
  }
}

bool CJNIXBMCWebView::Start(IWebBackendObserver& observer)
{
  State().Start(observer);
  return true;
}

void CJNIXBMCWebView::Stop()
{
  State().CloseRequests();
  CallView("closeAll", "()V");
  State().Stop();
}

bool CJNIXBMCWebView::HasCapability(WebCapability capability) const
{
  switch (capability)
  {
    case WebCapability::STORAGE_PROFILES:
      return HasProfiles();
    case WebCapability::INPUT_FROM_KODI:
    case WebCapability::CDM_FROM_KODI:
    case WebCapability::VIDEO_LAYER:
    case WebCapability::SOFTWARE_DECODING_CHOICE:
    case WebCapability::UPLINK:
    case WebCapability::TEXT_ENTRY_IN_ANY_FRAME:
      return false;
    case WebCapability::AUDIO_THROUGH_KODI:
      // WebView plays pages' audio through the system mixer
      return false;
    case WebCapability::PLATFORM_KEY_SYSTEMS:
      return CJNIMediaDrm::isCryptoSchemeSupported(CJNIUUID(WIDEVINE_UUID_MSB, WIDEVINE_UUID_LSB));
  }
  return false;
}

KODI::WINDOWING::PageSource CJNIXBMCWebView::GetPageSource() const
{
  return {KODI::WINDOWING::NativeViewKind::ANDROID_VIEW, {}};
}

std::string CJNIXBMCWebView::GetEngineProduct() const
{
  return ENGINE_PRODUCT;
}

std::string CJNIXBMCWebView::GetOwnedSchemeUrl(const std::string& scheme,
                                               const std::string& path) const
{
  return std::string("//") + OWNED_SCHEME_HOST + "/" + scheme + "/" + path;
}

void CJNIXBMCWebView::PrepareEngine(CEvent* cancel)
{
  CallView("prepare", "(Z)V", static_cast<jboolean>(cancel != nullptr));
}

void CJNIXBMCWebView::OpenView(WebViewId view, const WebViewSetup& setup)
{
  State().m_filters.AddView(view, setup);
  CallView("open", "(I[B)V", static_cast<jint>(view), ToBytes(SetupJson(setup)));
}

void CJNIXBMCWebView::CloseView(WebViewId view)
{
  State().SetViewLayer(view, nullptr);
  CallView("close", "(I)V", static_cast<jint>(view));
}

void CJNIXBMCWebView::SetViewVisible(WebViewId view, std::shared_ptr<IPageLayer> layer)
{
  State().SetViewLayer(view, std::move(layer));
  CallView("show", "(I)V", static_cast<jint>(view));
}

void CJNIXBMCWebView::SetViewPointerArea(WebViewId view, const std::optional<CRect>& area)
{
  CallView("setPointerInput", "(IZ)V", static_cast<jint>(view),
           static_cast<jboolean>(area.has_value()));
}

bool CJNIXBMCWebView::GetViewSize(WebViewId view, float& width, float& height) const
{
  // A view covers the whole screen, which is Kodi's GUI area.
  const auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  width = static_cast<float>(gfx.GetWidth());
  height = static_cast<float>(gfx.GetHeight());
  return State().IsViewOpen(view) && width > 0 && height > 0;
}

void CJNIXBMCWebView::LoadUrl(WebViewId view, const std::string& url)
{
  CallView("load", "(ILjava/lang/String;)V", static_cast<jint>(view), jcast<jhstring>(url));
}

void CJNIXBMCWebView::Navigate(WebViewId view, WebNavigation navigation)
{
  CallView("navigate", "(II)V", static_cast<jint>(view), static_cast<jint>(navigation));
}

void CJNIXBMCWebView::RunScript(WebViewId view, const std::string& script)
{
  CallView("evaluate", "(I[B)V", static_cast<jint>(view), ToBytes(script));
}

void CJNIXBMCWebView::SendKey(WebViewId view, WebRemoteKey key, bool down)
{
  // The scan code gives the page the key's DOM code.
  CallView("sendKey", "(IIIZ)V", static_cast<jint>(view), static_cast<jint>(KeyCodeOf(key)),
           static_cast<jint>(WebRemoteKeyInputCode(key)), static_cast<jboolean>(down));
}

void CJNIXBMCWebView::AnswerPageRequest(WebViewId view,
                                        WebRequestId request,
                                        const std::string& answer)
{
  State().m_pages.Answer(view, request, answer);
}

void CJNIXBMCWebView::AnswerDocumentRequest(WebViewId view,
                                            WebRequestId request,
                                            const std::optional<WebDocument>& document)
{
  State().m_documents.Answer(view, request, document);
}

void CJNIXBMCWebView::AnswerResourceRequest(WebViewId view,
                                            WebRequestId request,
                                            const std::optional<WebResource>& resource)
{
  State().m_resources.Answer(view, request, resource);
}

void CJNIXBMCWebView::ClearStorage(const std::string& profile)
{
  if (HasProfiles())
  {
    CallView("clearStorage", "(Ljava/lang/String;Ljava/lang/String;)V",
             jcast<jhstring>(ProfileName(profile)), jcast<jhstring>(profile));
    return;
  }
  // Without profiles of their own, the views share the WebView's data: nothing is the profile's.
  State().Notify([profile](IWebBackendObserver& observer) { observer.OnStorageCleared(profile); });
}

void CJNIXBMCWebView::SetContentFilterList(const std::string& name, const std::string& file)
{
  std::vector<WebViewId> created;
  const bool prepared = State().m_filters.SetList(name, file, created);
  if (!file.empty())
    State().Notify([&name, prepared](IWebBackendObserver& observer)
                   { observer.OnContentFilterListPrepared(name, prepared); });

  for (const WebViewId view : created)
  {
    if (State().IsViewOpen(view))
      State().Notify([view](IWebBackendObserver& observer) { observer.OnViewCreated(view); });
  }
}

// The views call on the UI thread, which Kodi's thread may wait for, so their calls into Kodi
// hold CXBMCApp::CUiThreadWaits.
void CJNIXBMCWebView::_viewCreated(JNIEnv* env, jclass clazz, jint view)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().SetViewOpen(view, true);
  if (State().m_filters.Created(view))
    State().Notify([view](IWebBackendObserver& observer) { observer.OnViewCreated(view); });
}

void CJNIXBMCWebView::_viewUnavailable(JNIEnv* env, jclass clazz, jint view, jstring reason)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().SetViewOpen(view, false);
  State().m_filters.RemoveView(view);
  State().Notify([view, text = ToString(reason)](IWebBackendObserver& observer)
                 { observer.OnViewUnavailable(view, text); });
}

void CJNIXBMCWebView::_viewClosed(JNIEnv* env, jclass clazz, jint view)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().SetViewOpen(view, false);
  State().m_filters.RemoveView(view);
  State().Notify([view](IWebBackendObserver& observer) { observer.OnViewClosed(view); });
}

void CJNIXBMCWebView::_viewExit(JNIEnv* env, jclass clazz, jint view)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().Notify([view](IWebBackendObserver& observer) { observer.OnViewExit(view); });
}

void CJNIXBMCWebView::_newDocument(JNIEnv* env, jclass clazz, jint view, jstring url)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().Notify([view, text = ToString(url)](IWebBackendObserver& observer)
                 { observer.OnViewNewDocument(view, text); });
}

void CJNIXBMCWebView::_url(JNIEnv* env, jclass clazz, jint view, jstring url)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().Notify([view, text = ToString(url)](IWebBackendObserver& observer)
                 { observer.OnViewUrl(view, text); });
}

void CJNIXBMCWebView::_title(JNIEnv* env, jclass clazz, jint view, jbyteArray title)
{
  const CXBMCApp::CUiThreadWaits waits;
  const std::vector<char> bytes = jcast<std::vector<char>>(title);
  State().Notify([view, text = std::string(bytes.begin(), bytes.end())](
                     IWebBackendObserver& observer) { observer.OnViewTitle(view, text); });
}

void CJNIXBMCWebView::_history(
    JNIEnv* env, jclass clazz, jint view, jboolean canGoBack, jboolean canGoForward)
{
  const CXBMCApp::CUiThreadWaits waits;
  const bool back = canGoBack == JNI_TRUE;
  const bool forward = canGoForward == JNI_TRUE;
  State().Notify([view, back, forward](IWebBackendObserver& observer)
                 { observer.OnViewHistory(view, back, forward); });
}

jbyteArray CJNIXBMCWebView::_pageRequest(JNIEnv* env, jclass clazz, jint view, jbyteArray body)
{
  const CXBMCApp::CUiThreadWaits waits;
  const std::vector<char> bytes = jcast<std::vector<char>>(body);
  const std::string answer =
      State().Request(State().m_pages, view,
                      [view, text = std::string(bytes.begin(), bytes.end())](
                          IWebBackendObserver& observer, WebRequestId request)
                      { observer.OnViewPageRequest(view, request, text); });
  return ToByteArray(env, answer);
}

jobjectArray CJNIXBMCWebView::_documentRequest(
    JNIEnv* env, jclass clazz, jint view, jstring url, jstring cookies)
{
  WebDocumentRequest document;
  document.url = ToString(url);
  document.cookies = ToString(cookies);
  const std::optional<WebDocument> answer =
      State().Request(State().m_documents, view,
                      [view, &document](IWebBackendObserver& observer, WebRequestId request)
                      { observer.OnViewDocumentRequest(view, request, document); });
  if (!answer || answer->body.empty())
    return nullptr;

  // {URL, MIME type, charset, body, cookies}
  jobjectArray result = env->NewObjectArray(5, env->FindClass("java/lang/Object"), nullptr);
  env->SetObjectArrayElement(result, 0, env->NewStringUTF(answer->url.c_str()));
  env->SetObjectArrayElement(result, 1, env->NewStringUTF(answer->mimeType.c_str()));
  env->SetObjectArrayElement(result, 2, env->NewStringUTF(answer->charset.c_str()));
  env->SetObjectArrayElement(result, 3, ToByteArray(env, answer->body));
  env->SetObjectArrayElement(result, 4, ToStringArray(env, answer->setCookies));
  return result;
}

jobjectArray CJNIXBMCWebView::_resourceRequest(JNIEnv* env, jclass clazz, jint view, jstring url)
{
  const std::optional<WebResource> answer = State().Request(
      State().m_resources, view,
      [view, text = ToString(url)](IWebBackendObserver& observer, WebRequestId request)
      { observer.OnViewResourceRequest(view, request, text); });
  if (!answer)
    return nullptr;

  // {MIME type, charset, body, Cache-Control or null}
  jobjectArray result = env->NewObjectArray(4, env->FindClass("java/lang/Object"), nullptr);
  env->SetObjectArrayElement(result, 0, env->NewStringUTF(answer->mimeType.c_str()));
  env->SetObjectArrayElement(result, 1, env->NewStringUTF(answer->charset.c_str()));
  env->SetObjectArrayElement(result, 2, ToByteArray(env, answer->body));
  if (answer->noStore)
    env->SetObjectArrayElement(result, 3, env->NewStringUTF("no-store"));
  return result;
}

jint CJNIXBMCWebView::_key(JNIEnv* env,
                           jclass clazz,
                           jint view,
                           jint keyCode,
                           jint metaState,
                           jboolean down,
                           jboolean repeat)
{
  const CXBMCApp::CUiThreadWaits waits;
  WebKey key;
  key.code = keyCode;
  key.keysym = KeysymFor(keyCode, metaState);
  key.combination = (metaState & (AMETA_CTRL_ON | AMETA_ALT_ON | AMETA_SHIFT_ON)) != 0;
  // Kodi gives the Back button the keysym of Backspace
  key.text = keyCode != AKEYCODE_BACK && CWebKeyRouter::TypesText(key.keysym);
  return static_cast<jint>(State().Key(view, key, down, repeat));
}

void CJNIXBMCWebView::_keyHeld(JNIEnv* env, jclass clazz, jint view)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().Notify([view](IWebBackendObserver& observer) { observer.OnViewKeyHeld(view); });
}

void CJNIXBMCWebView::_input(JNIEnv* env, jclass clazz, jint view)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().Notify([view](IWebBackendObserver& observer) { observer.OnViewInput(view); });
}

void CJNIXBMCWebView::_mediaReport(JNIEnv* env, jclass clazz, jint view, jstring report)
{
  const CXBMCApp::CUiThreadWaits waits;
  const std::optional<WebMediaState> state = State().TakeMediaReport(view, ToString(report));
  if (state)
    State().Notify([view, state = *state](IWebBackendObserver& observer)
                   { observer.OnViewMediaState(view, state); });
}

jboolean CJNIXBMCWebView::_blocks(JNIEnv* env,
                                  jclass clazz,
                                  jint view,
                                  jstring url,
                                  jstring topUrl,
                                  jboolean mainFrame,
                                  jstring method,
                                  jstring accept,
                                  jboolean range,
                                  jboolean ping)
{
  ContentLoad load;
  load.url = ToString(url);
  load.topUrl = ToString(topUrl);
  load.types = GuessContentResourceTypes(mainFrame, ToString(method), ToString(accept), load.url,
                                         range, ping);
  return State().m_filters.Blocks(view, load);
}

jstring CJNIXBMCWebView::_hiddenStyle(
    JNIEnv* env, jclass clazz, jint view, jstring url, jstring topUrl, jboolean mainFrame)
{
  ContentLoad document;
  document.url = ToString(url);
  document.topUrl = ToString(topUrl);
  document.types = mainFrame ? RESOURCE_TOP_DOCUMENT : RESOURCE_CHILD_DOCUMENT;
  const std::string style = State().m_filters.HiddenStyle(view, document);
  // selectors are ASCII, which the modified UTF-8 of JNI takes as it is
  return style.empty() ? nullptr : env->NewStringUTF(style.c_str());
}

jint CJNIXBMCWebView::_keyHoldTime(JNIEnv* env, jclass clazz)
{
  return static_cast<jint>(KODI::KEYBOARD::KEY_HOLD_TRESHOLD);
}

jboolean CJNIXBMCWebView::_selectsLikeEnter(JNIEnv* env, jclass clazz, jint keyCode)
{
  const XBMCKey key = TranslateKeyCode(keyCode);
  return key == XBMCK_RETURN || key == XBMCK_KP_ENTER;
}

void CJNIXBMCWebView::_handOver(JNIEnv* env, jclass clazz, jint view, jobject webView)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().HandOver(view, webView);
}

void CJNIXBMCWebView::_viewDestroyed(JNIEnv* env, jclass clazz, jint view)
{
  State().ViewDestroyed(view);
}

void CJNIXBMCWebView::_storageCleared(JNIEnv* env, jclass clazz, jstring storageProfile)
{
  const CXBMCApp::CUiThreadWaits waits;
  State().Notify([profile = ToString(storageProfile)](IWebBackendObserver& observer)
                 { observer.OnStorageCleared(profile); });
}

void CJNIXBMCWebView::_log(JNIEnv* env, jclass clazz, jstring message)
{
  CLog::Log(LOGINFO, "CJNIXBMCWebView: {}", ToString(message));
}

std::unique_ptr<IWebBackend> KODI::WEB::CreatePlatformWebBackend()
{
  return std::make_unique<CJNIXBMCWebView>();
}
