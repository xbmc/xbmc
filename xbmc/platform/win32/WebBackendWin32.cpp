/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebBackendWin32.h"

#include "URL.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/XBMC_keyboard.h"
#include "utils/log.h"
#include "web/WebInputLimits.h"
#include "web/WebKeyRouter.h"
#include "web/WebKeySystems.h"
#include "web/WebMediaReports.h"
#include "web/WebPointer.h"
#include "web/WebTextFocus.h"
#include "web/filters/ContentFilterViews.h"
#include "web/filters/ContentRuleMatcher.h"
#include "windowing/PageLayer.h"

#include "platform/win32/CharsetConverter.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include <WebView2.h>
#ifdef _MSC_VER
#include <WebView2EnvironmentOptions.h>
#endif
#include <dcomp.h>
#include <shlwapi.h>
#include <wrl/client.h>

using namespace KODI::WEB;
using KODI::PLATFORM::WINDOWS::FromW;
using KODI::PLATFORM::WINDOWS::ToW;
using KODI::WINDOWING::IPageLayer;
using KODI::WINDOWING::NativeViewKind;
using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT WM_RUN = WM_APP + 1;
constexpr const wchar_t* DISPATCH_CLASS = L"KodiWebBackendWin32";
// finds the installed Evergreen runtime; Kodi ships it beside kodi.exe
constexpr const wchar_t* LOADER = L"WebView2Loader.dll";

// keys pressed with these are shortcuts of Kodi rather than keys of a remote
constexpr int COMBINATION_MODIFIERS =
    XBMCKMOD_CTRL | XBMCKMOD_ALT | XBMCKMOD_SHIFT | XBMCKMOD_META | XBMCKMOD_SUPER;

// The scan code and extended-key bit of the word Kodi's window gets with WM_KEYDOWN and WM_KEYUP;
// the bits above them differ between a press, its repeats and its release.
constexpr uint32_t KEY_CODE_BITS = 0x1FF;

using CreateEnvironment =
    HRESULT(STDAPICALLTYPE*)(PCWSTR,
                             PCWSTR,
                             ICoreWebView2EnvironmentOptions*,
                             ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
using AvailableVersion = HRESULT(STDAPICALLTYPE*)(PCWSTR, LPWSTR*);

std::string Take(LPWSTR text)
{
  const std::string result = text ? FromW(text) : std::string();
  CoTaskMemFree(text);
  return result;
}

// The version of the WebView2 runtime installed on the machine; empty without one or the loader
std::string InstalledRuntime(HMODULE loader)
{
  const auto version = loader ? reinterpret_cast<AvailableVersion>(GetProcAddress(
                                    loader, "GetAvailableCoreWebView2BrowserVersionString"))
                              : nullptr;
  LPWSTR installed = nullptr;
  if (!version || FAILED(version(nullptr, &installed)) || !installed)
    return {};
  return Take(installed);
}

LPWSTR CoTaskCopy(const std::wstring& text)
{
  const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  auto* copy = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
  if (copy)
    std::memcpy(copy, text.c_str(), bytes);
  return copy;
}

template<typename I, typename M>
struct HandlerOf;

/*!
 * A WebView2 completion or event handler that runs a function; one per interface, as WebView2
 * takes them, without WRL's Callback() that MinGW lacks.
 */
template<typename I, typename... A>
struct HandlerOf<I, HRESULT (STDMETHODCALLTYPE I::*)(A...)>
{
  class Handler final : public I
  {
  public:
    explicit Handler(std::function<HRESULT(A...)> function) : m_function(std::move(function)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
    {
      if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(I)))
      {
        *object = static_cast<I*>(this);
        AddRef();
        return S_OK;
      }
      *object = nullptr;
      return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_references; }
    ULONG STDMETHODCALLTYPE Release() override
    {
      const ULONG left = --m_references;
      if (left == 0)
        delete this;
      return left;
    }
    HRESULT STDMETHODCALLTYPE Invoke(A... args) override { return m_function(args...); }

  private:
    std::atomic<ULONG> m_references{1};
    std::function<HRESULT(A...)> m_function;
  };
};

template<typename I, typename F>
ComPtr<I> Callback(F function)
{
  using Handler = typename HandlerOf<I, decltype(&I::Invoke)>::Handler;
  ComPtr<I> handler;
  handler.Attach(new Handler(std::move(function)));
  return handler;
}

class CSchemeRegistration final : public ICoreWebView2CustomSchemeRegistration
{
public:
  explicit CSchemeRegistration(std::wstring scheme) : m_scheme(std::move(scheme)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
  {
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, __uuidof(ICoreWebView2CustomSchemeRegistration)))
    {
      *object = static_cast<ICoreWebView2CustomSchemeRegistration*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++m_references; }
  ULONG STDMETHODCALLTYPE Release() override
  {
    const ULONG left = --m_references;
    if (left == 0)
      delete this;
    return left;
  }
  HRESULT STDMETHODCALLTYPE get_SchemeName(LPWSTR* value) override
  {
    *value = CoTaskCopy(m_scheme);
    return S_OK;
  }
  // a secure context, so that pages of the scheme get encrypted media
  HRESULT STDMETHODCALLTYPE get_TreatAsSecure(BOOL* value) override
  {
    *value = TRUE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_TreatAsSecure(BOOL) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE GetAllowedOrigins(UINT32* count, LPWSTR** origins) override
  {
    auto* all = static_cast<LPWSTR*>(CoTaskMemAlloc(sizeof(LPWSTR)));
    if (!all)
      return E_OUTOFMEMORY;
    all[0] = CoTaskCopy(L"*");
    *count = 1;
    *origins = all;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetAllowedOrigins(UINT32, LPCWSTR*) override { return S_OK; }
  // TreatAsSecure takes effect only with an authority component
  HRESULT STDMETHODCALLTYPE get_HasAuthorityComponent(BOOL* value) override
  {
    *value = TRUE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_HasAuthorityComponent(BOOL) override { return S_OK; }

private:
  std::atomic<ULONG> m_references{1};
  std::wstring m_scheme;
};

class CEnvironmentOptions final : public ICoreWebView2EnvironmentOptions,
                                  public ICoreWebView2EnvironmentOptions4
{
public:
  explicit CEnvironmentOptions(const std::set<std::string>& schemes)
  {
    for (const std::string& scheme : schemes)
    {
      m_schemes.emplace_back();
      m_schemes.back().Attach(new CSchemeRegistration(ToW(scheme)));
    }
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
  {
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, __uuidof(ICoreWebView2EnvironmentOptions)))
    {
      *object = static_cast<ICoreWebView2EnvironmentOptions*>(this);
      AddRef();
      return S_OK;
    }
    if (IsEqualIID(riid, __uuidof(ICoreWebView2EnvironmentOptions4)))
    {
      *object = static_cast<ICoreWebView2EnvironmentOptions4*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++m_references; }
  ULONG STDMETHODCALLTYPE Release() override
  {
    const ULONG left = --m_references;
    if (left == 0)
      delete this;
    return left;
  }
  HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* value) override
  {
    // pages start their media without a gesture, as on every other backend
    *value = CoTaskCopy(L"--autoplay-policy=no-user-gesture-required");
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* value) override
  {
    *value = CoTaskCopy(L"");
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* value) override
  {
    *value = CoTaskCopy(CORE_WEBVIEW_TARGET_PRODUCT_VERSION);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* value) override
  {
    *value = FALSE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override
  {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetCustomSchemeRegistrations(
      UINT32* count, ICoreWebView2CustomSchemeRegistration*** registrations) override
  {
    auto** all = static_cast<ICoreWebView2CustomSchemeRegistration**>(
        CoTaskMemAlloc(sizeof(void*) * (m_schemes.size() + 1)));
    if (!all)
      return E_OUTOFMEMORY;
    for (size_t i = 0; i < m_schemes.size(); ++i)
    {
      all[i] = m_schemes[i].Get();
      all[i]->AddRef();
    }
    *count = static_cast<UINT32>(m_schemes.size());
    *registrations = all;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  SetCustomSchemeRegistrations(UINT32, ICoreWebView2CustomSchemeRegistration**) override
  {
    return S_OK;
  }

private:
  std::atomic<ULONG> m_references{1};
  std::vector<ComPtr<ICoreWebView2CustomSchemeRegistration>> m_schemes;
};

/*!
 * A key as the DevTools protocol's Input.dispatchKeyEvent takes it. Windows has no virtual key for
 * a remote's color and trick-play keys and its channel and info keys, which carry the key codes of
 * OIPF (HbbTV) instead.
 */
struct DomKey
{
  const char* key;
  const char* code;
  int virtualKey;
  const char* text;
};

std::optional<DomKey> DomKeyOf(WebRemoteKey key)
{
  switch (key)
  {
    case WebRemoteKey::LEFT:
      return DomKey{"ArrowLeft", "ArrowLeft", VK_LEFT, nullptr};
    case WebRemoteKey::RIGHT:
      return DomKey{"ArrowRight", "ArrowRight", VK_RIGHT, nullptr};
    case WebRemoteKey::UP:
      return DomKey{"ArrowUp", "ArrowUp", VK_UP, nullptr};
    case WebRemoteKey::DOWN:
      return DomKey{"ArrowDown", "ArrowDown", VK_DOWN, nullptr};
    case WebRemoteKey::ENTER:
      return DomKey{"Enter", "Enter", VK_RETURN, "\r"};
    case WebRemoteKey::BACK:
      return DomKey{"BrowserBack", "BrowserBack", VK_BROWSER_BACK, nullptr};
    case WebRemoteKey::PAGE_UP:
      return DomKey{"PageUp", "PageUp", VK_PRIOR, nullptr};
    case WebRemoteKey::PAGE_DOWN:
      return DomKey{"PageDown", "PageDown", VK_NEXT, nullptr};
    case WebRemoteKey::DIGIT_0:
      return DomKey{"0", "Digit0", '0', "0"};
    case WebRemoteKey::DIGIT_1:
      return DomKey{"1", "Digit1", '1', "1"};
    case WebRemoteKey::DIGIT_2:
      return DomKey{"2", "Digit2", '2', "2"};
    case WebRemoteKey::DIGIT_3:
      return DomKey{"3", "Digit3", '3', "3"};
    case WebRemoteKey::DIGIT_4:
      return DomKey{"4", "Digit4", '4', "4"};
    case WebRemoteKey::DIGIT_5:
      return DomKey{"5", "Digit5", '5', "5"};
    case WebRemoteKey::DIGIT_6:
      return DomKey{"6", "Digit6", '6', "6"};
    case WebRemoteKey::DIGIT_7:
      return DomKey{"7", "Digit7", '7', "7"};
    case WebRemoteKey::DIGIT_8:
      return DomKey{"8", "Digit8", '8', "8"};
    case WebRemoteKey::DIGIT_9:
      return DomKey{"9", "Digit9", '9', "9"};
    case WebRemoteKey::RED:
      return DomKey{"ColorF0Red", "", 403, nullptr};
    case WebRemoteKey::GREEN:
      return DomKey{"ColorF1Green", "", 404, nullptr};
    case WebRemoteKey::YELLOW:
      return DomKey{"ColorF2Yellow", "", 405, nullptr};
    case WebRemoteKey::BLUE:
      return DomKey{"ColorF3Blue", "", 406, nullptr};
    case WebRemoteKey::PLAY:
      return DomKey{"MediaPlay", "", VK_PLAY, nullptr};
    case WebRemoteKey::PAUSE:
      return DomKey{"MediaPause", "", VK_PAUSE, nullptr};
    case WebRemoteKey::PLAY_PAUSE:
      return DomKey{"MediaPlayPause", "MediaPlayPause", VK_MEDIA_PLAY_PAUSE, nullptr};
    case WebRemoteKey::STOP:
      return DomKey{"MediaStop", "MediaStop", VK_MEDIA_STOP, nullptr};
    case WebRemoteKey::FAST_FORWARD:
      return DomKey{"MediaFastForward", "", 417, nullptr};
    case WebRemoteKey::REWIND:
      return DomKey{"MediaRewind", "", 412, nullptr};
    case WebRemoteKey::NEXT:
      return DomKey{"MediaTrackNext", "MediaTrackNext", VK_MEDIA_NEXT_TRACK, nullptr};
    case WebRemoteKey::PREVIOUS:
      return DomKey{"MediaTrackPrevious", "MediaTrackPrevious", VK_MEDIA_PREV_TRACK, nullptr};
    case WebRemoteKey::CHANNEL_UP:
      return DomKey{"ChannelUp", "", 427, nullptr};
    case WebRemoteKey::CHANNEL_DOWN:
      return DomKey{"ChannelDown", "", 428, nullptr};
    case WebRemoteKey::INFO:
      return DomKey{"Info", "", 457, nullptr};
  }
  return std::nullopt;
}

//! The DOM key names of the keys that type nothing, by Windows virtual key
const char* DomKeyNameOf(int virtualKey)
{
  static const std::map<int, const char*> names = {
      {VK_LEFT, "ArrowLeft"},
      {VK_RIGHT, "ArrowRight"},
      {VK_UP, "ArrowUp"},
      {VK_DOWN, "ArrowDown"},
      {VK_RETURN, "Enter"},
      {VK_BACK, "Backspace"},
      {VK_DELETE, "Delete"},
      {VK_ESCAPE, "Escape"},
      {VK_TAB, "Tab"},
      {VK_HOME, "Home"},
      {VK_END, "End"},
      {VK_PRIOR, "PageUp"},
      {VK_NEXT, "PageDown"},
      {VK_INSERT, "Insert"},
      {VK_BROWSER_BACK, "BrowserBack"},
      {VK_MEDIA_PLAY_PAUSE, "MediaPlayPause"},
      {VK_MEDIA_STOP, "MediaStop"},
      {VK_MEDIA_NEXT_TRACK, "MediaTrackNext"},
      {VK_MEDIA_PREV_TRACK, "MediaTrackPrevious"},
  };
  const auto it = names.find(virtualKey);
  return it != names.end() ? it->second : nullptr;
}

std::string JsonString(const std::string& text)
{
  std::string json = "\"";
  for (const char c : text)
  {
    switch (c)
    {
      case '"':
        json += "\\\"";
        break;
      case '\\':
        json += "\\\\";
        break;
      case '\r':
        json += "\\r";
        break;
      case '\n':
        json += "\\n";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20)
        {
          char escaped[8];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
          json += escaped;
        }
        else
          json += c;
    }
  }
  return json + "\"";
}

//! The parameters of Input.dispatchKeyEvent for one press or release
std::wstring KeyEventParameters(const std::string& key,
                                const std::string& code,
                                int virtualKey,
                                const std::string& text,
                                bool down)
{
  std::string json = "{\"type\":";
  json += down ? (text.empty() ? "\"rawKeyDown\"" : "\"keyDown\"") : "\"keyUp\"";
  json += ",\"key\":" + JsonString(key) + ",\"code\":" + JsonString(code);
  json += ",\"windowsVirtualKeyCode\":" + std::to_string(virtualKey);
  json += ",\"nativeVirtualKeyCode\":" + std::to_string(virtualKey);
  if (down && !text.empty())
    json += ",\"text\":" + JsonString(text) + ",\"unmodifiedText\":" + JsonString(text);
  return ToW(json + "}");
}

//! The parameters for a key Kodi's keyboard gave, from the scan code Kodi's window got
std::wstring KeyEventParameters(const XBMC_keysym& keysym, bool down)
{
  const UINT scancode = (keysym.scancode & 0xFF) | ((keysym.scancode & 0x100) ? 0xE000 : 0);
  const int virtualKey = static_cast<int>(MapVirtualKeyW(scancode, MAPVK_VSC_TO_VK_EX));
  std::string text;
  if (keysym.unicode >= 0x20 && !(keysym.mod & (XBMCKMOD_CTRL | XBMCKMOD_ALT)))
    text = FromW(std::wstring(1, static_cast<wchar_t>(keysym.unicode)));
  const char* name = DomKeyNameOf(virtualKey);
  return KeyEventParameters(name ? name : text, "", virtualKey, name ? "" : text, down);
}

uint32_t ResourceTypesOf(COREWEBVIEW2_WEB_RESOURCE_CONTEXT context, bool mainFrameDocument)
{
  switch (context)
  {
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT:
      return mainFrameDocument ? RESOURCE_TOP_DOCUMENT : RESOURCE_CHILD_DOCUMENT;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_STYLESHEET:
      return RESOURCE_STYLE_SHEET;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_IMAGE:
      return RESOURCE_IMAGE;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_MEDIA:
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_TEXT_TRACK:
      return RESOURCE_MEDIA;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_FONT:
      return RESOURCE_FONT;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_SCRIPT:
      return RESOURCE_SCRIPT;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_XML_HTTP_REQUEST:
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_FETCH:
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_EVENT_SOURCE:
      return RESOURCE_FETCH;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_WEBSOCKET:
      return RESOURCE_WEBSOCKET;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_PING:
      return RESOURCE_PING;
    case COREWEBVIEW2_WEB_RESOURCE_CONTEXT_CSP_VIOLATION_REPORT:
      return RESOURCE_CSP_REPORT;
    default:
      return RESOURCE_OTHER;
  }
}

std::string Hex(const std::string& bytes)
{
  static const char digits[] = "0123456789abcdef";
  std::string hex;
  for (const char c : bytes)
  {
    hex += digits[(static_cast<unsigned char>(c) >> 4) & 0xF];
    hex += digits[static_cast<unsigned char>(c) & 0xF];
  }
  return hex;
}

//! The URL schemes Kodi's own owners name, registered whenever the engine starts, as WebView2 takes
//! its schemes when it starts only: that of HbbTV applications (CPVRGUIHbbTVApplication)
constexpr const char* KODI_SCHEMES[] = {"orb"};

//! WebView2 names a profile by at most 64 ASCII characters; a key's hex takes 40
std::wstring ProfileNameOf(const std::string& storageProfile)
{
  return ToW(Hex(StorageProfileKey(storageProfile)));
}

//! window.kodimedia for the script of MediaReportScript(): the main frame posts to Kodi, the other
//! frames through the main frame, whose chrome.webview reaches the backend, under the name the main
//! frame gives the sending frame's window
constexpr const char* MEDIA_HANDLER_SCRIPT = R"JS((function () {
  if (window.kodimedia)
    return;
  if (window === window.top) {
    var post = function (m) { window.chrome.webview.postMessage('kodimedia:' + m); };
    var senders = new WeakMap();
    var count = 0;
    window.addEventListener('message', function (e) {
      if (!e.source || !e.data || typeof e.data.kodimedia !== 'string')
        return;
      var colon = e.data.kodimedia.lastIndexOf(':');
      if (colon < 0)
        return;
      if (!senders.has(e.source))
        senders.set(e.source, 'frame' + ++count);
      post(senders.get(e.source) + e.data.kodimedia.slice(colon));
    });
    window.kodimedia = { postMessage: post };
  } else {
    window.kodimedia = { postMessage: function (m) { window.top.postMessage({ kodimedia: m }, '*'); } };
  }
})();)JS";
constexpr std::string_view MEDIA_MESSAGE_PREFIX = "kodimedia:";

//! window.close() of the main frame asks Kodi to leave, see IWebBackendObserver::OnViewExit();
//! Chromium itself closes only a window whose history has one entry
constexpr const char* EXIT_SCRIPT = R"JS((function () {
  var webview = window.chrome.webview;
  window.close = function () { webview.postMessage('kodiexit'); };
})();)JS";
constexpr std::string_view EXIT_MESSAGE = "kodiexit";

std::string MainFrameOnly(const std::string& source)
{
  return "if (window === window.top) {\n" + source + "\n}";
}

ComPtr<IStream> StreamOf(const std::string& body)
{
  ComPtr<IStream> stream;
  stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(body.data()),
                                  static_cast<UINT>(body.size())));
  return stream;
}

std::wstring ContentType(const std::string& mimeType, const std::string& charset)
{
  std::string type = mimeType.empty() ? "application/octet-stream" : mimeType;
  if (!charset.empty())
    type += "; charset=" + charset;
  return ToW("Content-Type: " + type);
}

//! Whether the frame at \p frameUrl has the origin of the main document at \p documentUrl or one of
//! the \p ownedSchemes
bool OfDocumentOrigin(const std::string& frameUrl,
                      const std::string& documentUrl,
                      const std::vector<std::string>& ownedSchemes)
{
  const CURL frame(frameUrl);
  const CURL document(documentUrl);
  if (std::ranges::find(ownedSchemes, frame.GetProtocol()) != ownedSchemes.end())
    return true;
  return frame.GetProtocol() == document.GetProtocol() &&
         frame.GetHostName() == document.GetHostName() && frame.GetPort() == document.GetPort();
}

} // namespace

namespace KODI::WEB
{

/*!
 * What the backend's threads share. WebView2 is used on one single-threaded apartment of the
 * backend's own with a message-only window, as Kodi's main thread is a multithreaded apartment
 * (Win32 only: a CoreWindow port would use its dispatcher). The observer is called on a thread of
 * its own, in order, so that its calls may block; keys are answered at once on Kodi's thread.
 */
class CWebBackendWin32State : public std::enable_shared_from_this<CWebBackendWin32State>
{
public:
  explicit CWebBackendWin32State(std::unique_ptr<IWebBackendWin32Host> host)
    : m_host(std::move(host)),
      m_browserExited(CreateEventW(nullptr, TRUE, TRUE, nullptr))
  {
  }
  ~CWebBackendWin32State()
  {
    if (m_browserExited)
      CloseHandle(m_browserExited);
  }

  IWebBackendWin32Host& Host() const { return *m_host; }

  bool StartThreads(IWebBackendObserver& observer);
  void StopThreads();

  //! Run on the WebView2 thread, later; false if it will not run
  bool Post(std::function<void()> work);
  //! Run on the WebView2 thread and return once it ran
  void Run(std::function<void()> work);
  //! Call the observer on the observer's thread, in order
  void Notify(std::function<void(IWebBackendObserver&)> call);
  WebKeyTarget Key(WebViewId view, const WebKey& key, bool down, bool repeat);
  void KeyHeld(WebViewId view);
  void ViewInput(WebViewId view);

  // Any thread.
  std::string EngineVersion() const;
  WebViewId ShownView() const;
  std::optional<CRect> PointerArea(WebViewId view) const;
  CSize ViewSize(WebViewId view) const;
  void SetPointerArea(WebViewId view, const std::optional<CRect>& area);
  void AwaitEngineState();
  void AwaitBrowserExit();

  // The WebView2 thread only.
  void StartEngine();
  void OpenView(WebViewId view, const WebViewSetup& setup);
  void CloseView(WebViewId view);
  void ShowView(WebViewId view, std::shared_ptr<IPageLayer> layer);
  void FitView(WebViewId view);
  void LoadUrl(WebViewId view, const std::string& url);
  void Navigate(WebViewId view, WebNavigation navigation);
  void RunScript(WebViewId view, const std::string& script);
  void SendKey(WebViewId view, std::wstring parameters);
  void SendMouse(WebViewId view, COREWEBVIEW2_MOUSE_EVENT_KIND kind, UINT32 data, const CPoint& at);
  void AnswerPageRequest(WebViewId view, WebRequestId request, const std::string& answer);
  void AnswerDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebDocument>& document);
  void AnswerResourceRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebResource>& resource);
  void ClearStorage(const std::string& profile);
  void EndEngine();

  CContentFilterViews m_filters;

  // Kodi's input thread only
  std::set<uint32_t> m_viewKeys;
  std::optional<XBMC_keysym> m_keptKey;
  WebViewId m_keyView{INVALID_WEB_VIEW};
  bool m_passingToKodi{false};

private:
  enum class EngineState
  {
    STOPPED,
    STARTING,
    READY,
    FAILED,
  };

  struct Pending
  {
    ComPtr<ICoreWebView2ScriptDialogOpeningEventArgs> dialog;
    ComPtr<ICoreWebView2WebResourceRequestedEventArgs> resource;
    ComPtr<ICoreWebView2Deferral> deferral;
  };

  struct View
  {
    WebViewSetup setup;
    ComPtr<ICoreWebView2CompositionController> composition;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    std::shared_ptr<IPageLayer> layer;
    void* container{nullptr};
    std::map<WebRequestId, Pending> requests;
    std::deque<std::wstring> keys;
    bool keySending{false};
    CWebMediaReports media;
    std::string mainFrameUrl;
    //! WebView2's rasterization scale the view was fitted at
    double scale{0.0};
    int scriptsPending{0};
    bool created{false};
    //! OnViewExit() came since the last LoadUrl()
    bool exitSent{false};
  };

  void RunThread(std::promise<bool>& ready);
  void RunNotifier();
  void SetEngineState(EngineState state);
  void SetBrowserRunning(bool running);
  void OnEnvironment(HRESULT result, ICoreWebView2Environment* environment);
  void CreateView(WebViewId view);
  void OnController(WebViewId view,
                    HRESULT result,
                    ICoreWebView2CompositionController* composition);
  void AddScript(WebViewId view, const std::string& source);
  void ScriptAdded(WebViewId view);
  void ListenTo(WebViewId view, ICoreWebView2* webview);
  void ViewExit(WebViewId view);
  void OnScriptDialog(WebViewId view, ICoreWebView2ScriptDialogOpeningEventArgs* args);
  void OnResourceRequested(WebViewId view, ICoreWebView2WebResourceRequestedEventArgs* args);
  void OnWebMessage(WebViewId view, const std::string& message);
  void SendNextKey(WebViewId view);
  void ForgetView(WebViewId view);
  WebRequestId NextRequest() { return ++m_lastRequest; }

  const std::unique_ptr<IWebBackendWin32Host> m_host;

  // the WebView2 thread
  std::thread m_thread;
  HWND m_dispatch{nullptr};
  HMODULE m_loader{nullptr};
  ComPtr<ICoreWebView2Environment> m_environment;
  //! An ended engine's environment until its browser process exited: only a live environment
  //! reports that
  ComPtr<ICoreWebView2Environment> m_exiting;
  std::map<WebViewId, View> m_views;
  std::vector<WebViewId> m_waitingViews;
  std::vector<std::string> m_waitingClears;
  std::set<std::string> m_schemes{std::begin(KODI_SCHEMES), std::end(KODI_SCHEMES)};
  std::map<std::string, ComPtr<ICoreWebView2Controller>> m_clearing;
  WebRequestId m_lastRequest{0};

  // the observer's thread
  std::thread m_notifier;
  std::mutex m_callsSection;
  std::condition_variable m_callsChanged;
  std::deque<std::function<void(IWebBackendObserver&)>> m_calls;
  bool m_notifying{false};
  std::mutex m_observerSection;
  IWebBackendObserver* m_observer{nullptr};

  // any thread
  mutable std::mutex m_section;
  std::condition_variable m_engineChanged;
  EngineState m_engine{EngineState::STOPPED};
  bool m_browserRunning{false};
  //! Set while no browser process runs, for a wait that also takes the messages sent to it
  HANDLE m_browserExited{nullptr};
  std::string m_engineVersion;
  WebViewId m_shownView{INVALID_WEB_VIEW};
  std::map<WebViewId, CRect> m_pointerAreas;
  std::map<WebViewId, CSize> m_sizes;
};

} // namespace KODI::WEB

namespace
{
LRESULT CALLBACK DispatchProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
  if (message == WM_RUN)
  {
    std::unique_ptr<std::function<void()>> work(reinterpret_cast<std::function<void()>*>(lParam));
    (*work)();
    return 0;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

// Waits for the event while taking the messages other threads send to the waiting thread's
// windows: a view's window is a child of Kodi's, and WebView2 waits on Kodi's thread to close it.
void AwaitTakingSentMessages(HANDLE event)
{
  while (MsgWaitForMultipleObjectsEx(1, &event, INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE) ==
         WAIT_OBJECT_0 + 1)
  {
    MSG message;
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
  }
}
} // namespace

bool CWebBackendWin32State::StartThreads(IWebBackendObserver& observer)
{
  {
    std::unique_lock lock(m_observerSection);
    m_observer = &observer;
  }
  {
    std::unique_lock lock(m_callsSection);
    m_notifying = true;
  }
  m_notifier = std::thread([this] { RunNotifier(); });

  std::promise<bool> ready;
  std::future<bool> started = ready.get_future();
  m_thread = std::thread([this, &ready] { RunThread(ready); });
  if (started.get())
    return true;

  m_thread.join();
  StopThreads();
  return false;
}

void CWebBackendWin32State::StopThreads()
{
  if (m_thread.joinable())
  {
    Post([] { PostQuitMessage(0); });
    m_thread.join();
  }
  {
    std::unique_lock lock(m_callsSection);
    m_notifying = false;
  }
  m_callsChanged.notify_all();
  if (m_notifier.joinable())
    m_notifier.join();
  std::unique_lock lock(m_observerSection);
  m_observer = nullptr;
}

void CWebBackendWin32State::RunThread(std::promise<bool>& ready)
{
  const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = DispatchProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = DISPATCH_CLASS;
  RegisterClassExW(&windowClass);
  m_dispatch = CreateWindowExW(0, DISPATCH_CLASS, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                               windowClass.hInstance, nullptr);
  if (FAILED(apartment) || !m_dispatch)
  {
    CLog::Log(LOGERROR, "CWebBackendWin32: no thread for WebView2 (0x{:08x})",
              static_cast<unsigned long>(apartment));
    ready.set_value(false);
    return;
  }
  ready.set_value(true);

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0)
  {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  EndEngine();
  DestroyWindow(m_dispatch);
  m_dispatch = nullptr;
  if (m_loader)
    FreeLibrary(m_loader);
  m_loader = nullptr;
  CoUninitialize();
}

void CWebBackendWin32State::RunNotifier()
{
  std::unique_lock lock(m_callsSection);
  while (true)
  {
    m_callsChanged.wait(lock, [this] { return !m_calls.empty() || !m_notifying; });
    if (m_calls.empty())
      return;
    auto call = std::move(m_calls.front());
    m_calls.pop_front();
    lock.unlock();
    {
      std::unique_lock observerLock(m_observerSection);
      if (m_observer)
        call(*m_observer);
    }
    lock.lock();
  }
}

bool CWebBackendWin32State::Post(std::function<void()> work)
{
  auto* posted = new std::function<void()>(std::move(work));
  if (m_dispatch && PostMessageW(m_dispatch, WM_RUN, 0, reinterpret_cast<LPARAM>(posted)))
    return true;
  delete posted;
  return false;
}

void CWebBackendWin32State::Run(std::function<void()> work)
{
  const std::shared_ptr<void> ran(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
  const auto runAndSignal = [work = std::move(work), ran]
  {
    work();
    SetEvent(ran.get());
  };
  if (ran.get() && Post(runAndSignal))
    AwaitTakingSentMessages(ran.get());
}

void CWebBackendWin32State::Notify(std::function<void(IWebBackendObserver&)> call)
{
  {
    std::unique_lock lock(m_callsSection);
    m_calls.push_back(std::move(call));
  }
  m_callsChanged.notify_one();
}

WebKeyTarget CWebBackendWin32State::Key(WebViewId view, const WebKey& key, bool down, bool repeat)
{
  std::unique_lock lock(m_observerSection);
  return m_observer ? m_observer->OnViewKey(view, key, down, repeat) : WebKeyTarget::KODI;
}

void CWebBackendWin32State::KeyHeld(WebViewId view)
{
  std::unique_lock lock(m_observerSection);
  if (m_observer)
    m_observer->OnViewKeyHeld(view);
}

void CWebBackendWin32State::ViewInput(WebViewId view)
{
  Notify([view](IWebBackendObserver& observer) { observer.OnViewInput(view); });
}

std::string CWebBackendWin32State::EngineVersion() const
{
  std::unique_lock lock(m_section);
  return m_engineVersion;
}

WebViewId CWebBackendWin32State::ShownView() const
{
  std::unique_lock lock(m_section);
  return m_engine == EngineState::READY ? m_shownView : INVALID_WEB_VIEW;
}

std::optional<CRect> CWebBackendWin32State::PointerArea(WebViewId view) const
{
  std::unique_lock lock(m_section);
  const auto it = m_pointerAreas.find(view);
  if (it == m_pointerAreas.end())
    return std::nullopt;
  return it->second;
}

CSize CWebBackendWin32State::ViewSize(WebViewId view) const
{
  std::unique_lock lock(m_section);
  const auto it = m_sizes.find(view);
  return it != m_sizes.end() ? it->second : CSize();
}

void CWebBackendWin32State::SetPointerArea(WebViewId view, const std::optional<CRect>& area)
{
  std::unique_lock lock(m_section);
  if (area)
    m_pointerAreas[view] = *area;
  else
    m_pointerAreas.erase(view);
}

void CWebBackendWin32State::SetEngineState(EngineState state)
{
  {
    std::unique_lock lock(m_section);
    m_engine = state;
  }
  m_engineChanged.notify_all();
}

void CWebBackendWin32State::SetBrowserRunning(bool running)
{
  std::unique_lock lock(m_section);
  m_browserRunning = running;
  if (running)
    ResetEvent(m_browserExited);
  else
    SetEvent(m_browserExited);
}

void CWebBackendWin32State::AwaitEngineState()
{
  std::unique_lock lock(m_section);
  m_engineChanged.wait(
      lock, [this] { return m_engine == EngineState::READY || m_engine == EngineState::FAILED; });
}

void CWebBackendWin32State::AwaitBrowserExit()
{
  AwaitTakingSentMessages(m_browserExited);
}

void CWebBackendWin32State::StartEngine()
{
  {
    std::unique_lock lock(m_section);
    if (m_engine != EngineState::STOPPED)
      return;
  }
  SetEngineState(EngineState::STARTING);

  if (!m_loader)
    m_loader = LoadLibraryW(LOADER);
  const auto create = m_loader ? reinterpret_cast<CreateEnvironment>(GetProcAddress(
                                     m_loader, "CreateCoreWebView2EnvironmentWithOptions"))
                               : nullptr;
  const std::string installed = InstalledRuntime(m_loader);
  if (!create || installed.empty())
  {
    CLog::Log(LOGERROR, "CWebBackendWin32: no WebView2 runtime (loader {})",
              m_loader ? "found" : "missing");
    SetEngineState(EngineState::FAILED);
    return;
  }
  {
    std::unique_lock lock(m_section);
    m_engineVersion = installed;
  }
  CLog::Log(LOGINFO, "CWebBackendWin32: WebView2 runtime {}, URL schemes of Kodi: {}",
            EngineVersion(), m_schemes.size());

  ComPtr<ICoreWebView2EnvironmentOptions> options;
  options.Attach(new CEnvironmentOptions(m_schemes));
  const auto self = shared_from_this();
  const HRESULT result =
      create(nullptr, m_host->GetUserDataFolder().c_str(), options.Get(),
             Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                 [self](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT
                 {
                   self->OnEnvironment(result, environment);
                   return S_OK;
                 })
                 .Get());
  if (FAILED(result))
    OnEnvironment(result, nullptr);
}

void CWebBackendWin32State::OnEnvironment(HRESULT result, ICoreWebView2Environment* environment)
{
  if (FAILED(result) || !environment)
  {
    CLog::Log(LOGERROR, "CWebBackendWin32: WebView2 did not start (0x{:08x})",
              static_cast<unsigned long>(result));
    SetEngineState(EngineState::FAILED);
    for (const WebViewId view : std::exchange(m_waitingViews, {}))
    {
      m_views.erase(view);
      Notify([view](IWebBackendObserver& observer)
             { observer.OnViewUnavailable(view, "WebView2 did not start"); });
    }
    for (const std::string& profile : std::exchange(m_waitingClears, {}))
      CLog::Log(LOGERROR, "CWebBackendWin32: storage of '{}' not cleared, WebView2 did not start",
                profile);
    return;
  }

  m_environment = environment;
  ComPtr<ICoreWebView2Environment5> environment5;
  if (SUCCEEDED(m_environment.As(&environment5)))
  {
    const auto self = shared_from_this();
    EventRegistrationToken token;
    environment5->add_BrowserProcessExited(
        Callback<ICoreWebView2BrowserProcessExitedEventHandler>(
            [self](ICoreWebView2Environment* sender,
                   ICoreWebView2BrowserProcessExitedEventArgs*) -> HRESULT
            {
              if (self->m_exiting.Get() == sender)
                self->m_exiting.Reset();
              self->SetBrowserRunning(false);
              return S_OK;
            })
            .Get(),
        &token);
  }

  WebEngineAbilities abilities;
  abilities.engine = "WebView2 " + EngineVersion();
  abilities.encryptedMedia = true;
  Notify([abilities](IWebBackendObserver& observer) { observer.OnEngineAbilities(abilities); });
  SetEngineState(EngineState::READY);

  for (const WebViewId view : std::exchange(m_waitingViews, {}))
    CreateView(view);
  for (const std::string& profile : std::exchange(m_waitingClears, {}))
    ClearStorage(profile);
}

void CWebBackendWin32State::OpenView(WebViewId view, const WebViewSetup& setup)
{
  View& opened = m_views[view];
  opened.setup = setup;
  const bool filtersReady = m_filters.AddView(view, setup);

  EngineState engine;
  {
    std::unique_lock lock(m_section);
    engine = m_engine;
  }
  const auto missing = std::ranges::find_if(setup.ownedSchemes, [this](const std::string& scheme)
                                            { return !m_schemes.contains(scheme); });
  if (engine == EngineState::READY && missing != setup.ownedSchemes.end())
  {
    // WebView2 takes its URL schemes when it starts only
    m_schemes.insert(setup.ownedSchemes.begin(), setup.ownedSchemes.end());
    m_views.erase(view);
    m_filters.RemoveView(view);
    Notify(
        [view, scheme = *missing](IWebBackendObserver& observer)
        {
          observer.OnEngineStale();
          observer.OnViewUnavailable(view, "WebView2 runs without the URL scheme " + scheme +
                                               " and takes it when it starts again");
        });
    return;
  }
  if (engine == EngineState::FAILED)
  {
    m_views.erase(view);
    m_filters.RemoveView(view);
    Notify([view](IWebBackendObserver& observer)
           { observer.OnViewUnavailable(view, "WebView2 did not start"); });
    return;
  }

  m_schemes.insert(setup.ownedSchemes.begin(), setup.ownedSchemes.end());
  if (!filtersReady)
    CLog::Log(LOGDEBUG, "CWebBackendWin32: view {} waits for its content filter lists", view);
  if (engine == EngineState::READY)
  {
    CreateView(view);
    return;
  }
  m_waitingViews.push_back(view);
  StartEngine();
}

void CWebBackendWin32State::CreateView(WebViewId view)
{
  const auto it = m_views.find(view);
  ComPtr<ICoreWebView2Environment10> environment;
  ComPtr<ICoreWebView2ControllerOptions> options;
  if (it == m_views.end() || FAILED(m_environment.As(&environment)) ||
      FAILED(environment->CreateCoreWebView2ControllerOptions(&options)))
  {
    OnController(view, E_NOINTERFACE, nullptr);
    return;
  }

  options->put_ProfileName(ProfileNameOf(it->second.setup.storageProfile).c_str());
  options->put_IsInPrivateModeEnabled(FALSE);
  ComPtr<ICoreWebView2ControllerOptions3> options3;
  if (SUCCEEDED(options.As(&options3)))
  {
    // WebView2 takes alpha 0 or 255 only
    const BYTE alpha = it->second.setup.transparent ? 0 : 255;
    const COREWEBVIEW2_COLOR background = {alpha, 255, 255, 255};
    options3->put_DefaultBackgroundColor(background);
  }

  const auto self = shared_from_this();
  const HRESULT result = environment->CreateCoreWebView2CompositionControllerWithOptions(
      m_host->GetWindow(), options.Get(),
      Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
          [self, view](HRESULT result, ICoreWebView2CompositionController* composition) -> HRESULT
          {
            self->OnController(view, result, composition);
            return S_OK;
          })
          .Get());
  if (FAILED(result))
    OnController(view, result, nullptr);
}

void CWebBackendWin32State::OnController(WebViewId view,
                                         HRESULT result,
                                         ICoreWebView2CompositionController* composition)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
  {
    ComPtr<ICoreWebView2Controller> closed;
    if (composition && SUCCEEDED(composition->QueryInterface(IID_PPV_ARGS(&closed))))
      closed->Close();
    return;
  }
  View& opened = it->second;
  if (FAILED(result) || !composition ||
      FAILED(composition->QueryInterface(IID_PPV_ARGS(&opened.controller))) ||
      FAILED(opened.controller->get_CoreWebView2(&opened.webview)))
  {
    CLog::Log(LOGERROR, "CWebBackendWin32: no view {} (0x{:08x})", view,
              static_cast<unsigned long>(result));
    ForgetView(view);
    Notify([view](IWebBackendObserver& observer)
           { observer.OnViewUnavailable(view, "WebView2 made no view"); });
    return;
  }
  opened.composition = composition;
  SetBrowserRunning(true);

  ComPtr<ICoreWebView2Controller3> controller3;
  if (SUCCEEDED(opened.controller.As(&controller3)))
  {
    const auto self = shared_from_this();
    EventRegistrationToken token;
    controller3->add_RasterizationScaleChanged(
        Callback<ICoreWebView2RasterizationScaleChangedEventHandler>(
            [self, view](ICoreWebView2Controller*, IUnknown*) -> HRESULT
            {
              self->FitView(view);
              return S_OK;
            })
            .Get(),
        &token);
  }
  FitView(view);
  opened.controller->put_IsVisible(FALSE);

  ComPtr<ICoreWebView2Settings> settings;
  if (SUCCEEDED(opened.webview->get_Settings(&settings)))
  {
    settings->put_AreDefaultScriptDialogsEnabled(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    settings->put_AreDevToolsEnabled(FALSE);
    ComPtr<ICoreWebView2Settings2> settings2;
    if (!opened.setup.userAgent.empty() && SUCCEEDED(settings.As(&settings2)))
      settings2->put_UserAgent(ToW(opened.setup.userAgent).c_str());
    ComPtr<ICoreWebView2Settings3> settings3;
    if (SUCCEEDED(settings.As(&settings3)))
      settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
  }

  ListenTo(view, opened.webview.Get());

  // the view is created once its scripts run in its first document
  opened.scriptsPending = 1;
  AddScript(view, MainFrameOnly(EXIT_SCRIPT));
  AddScript(view, MEDIA_HANDLER_SCRIPT);
  AddScript(view, MediaReportScript());
  for (const WebScript& script : opened.setup.documentStartScripts)
    AddScript(view, script.allFrames ? script.source : MainFrameOnly(script.source));
  ScriptAdded(view);
}

void CWebBackendWin32State::AddScript(WebViewId view, const std::string& source)
{
  View& opened = m_views.at(view);
  ++opened.scriptsPending;
  const auto self = shared_from_this();
  const HRESULT result = opened.webview->AddScriptToExecuteOnDocumentCreated(
      ToW(source).c_str(),
      Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
          [self, view](HRESULT result, LPCWSTR) -> HRESULT
          {
            if (FAILED(result))
              CLog::Log(LOGERROR, "CWebBackendWin32: a script of view {} failed (0x{:08x})", view,
                        static_cast<unsigned long>(result));
            self->ScriptAdded(view);
            return S_OK;
          })
          .Get());
  if (FAILED(result))
    ScriptAdded(view);
}

void CWebBackendWin32State::ScriptAdded(WebViewId view)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || --it->second.scriptsPending > 0 || it->second.created)
    return;
  it->second.created = true;
  if (m_filters.Created(view))
    Notify([view](IWebBackendObserver& observer) { observer.OnViewCreated(view); });
}

void CWebBackendWin32State::ListenTo(WebViewId view, ICoreWebView2* webview)
{
  const auto self = shared_from_this();
  EventRegistrationToken token;

  webview->add_SourceChanged(
      Callback<ICoreWebView2SourceChangedEventHandler>(
          [self, view](ICoreWebView2* sender, ICoreWebView2SourceChangedEventArgs*) -> HRESULT
          {
            LPWSTR source = nullptr;
            sender->get_Source(&source);
            self->Notify([view, url = Take(source)](IWebBackendObserver& observer)
                         { observer.OnViewUrl(view, url); });
            return S_OK;
          })
          .Get(),
      &token);

  // SourceChanged misses a reload, which keeps the source
  webview->add_ContentLoading(
      Callback<ICoreWebView2ContentLoadingEventHandler>(
          [self, view](ICoreWebView2* sender, ICoreWebView2ContentLoadingEventArgs*) -> HRESULT
          {
            LPWSTR source = nullptr;
            sender->get_Source(&source);
            self->Notify([view, url = Take(source)](IWebBackendObserver& observer)
                         { observer.OnViewNewDocument(view, url); });
            return S_OK;
          })
          .Get(),
      &token);

  webview->add_HistoryChanged(
      Callback<ICoreWebView2HistoryChangedEventHandler>(
          [self, view](ICoreWebView2* sender, IUnknown*) -> HRESULT
          {
            BOOL back = FALSE;
            BOOL forward = FALSE;
            sender->get_CanGoBack(&back);
            sender->get_CanGoForward(&forward);
            self->Notify([view, back, forward](IWebBackendObserver& observer)
                         { observer.OnViewHistory(view, back != FALSE, forward != FALSE); });
            return S_OK;
          })
          .Get(),
      &token);

  webview->add_DocumentTitleChanged(
      Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
          [self, view](ICoreWebView2* sender, IUnknown*) -> HRESULT
          {
            LPWSTR title = nullptr;
            sender->get_DocumentTitle(&title);
            self->Notify([view, text = Take(title)](IWebBackendObserver& observer)
                         { observer.OnViewTitle(view, text); });
            return S_OK;
          })
          .Get(),
      &token);

  const auto exit = [self, view](ICoreWebView2*, IUnknown*) -> HRESULT
  {
    self->ViewExit(view);
    return S_OK;
  };
  webview->add_WindowCloseRequested(
      Callback<ICoreWebView2WindowCloseRequestedEventHandler>(exit).Get(), &token);

  // a page shows one document at a time: a new window's document replaces the page's
  const auto newWindow = [](ICoreWebView2* sender,
                            ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT
  {
    LPWSTR uri = nullptr;
    args->get_Uri(&uri);
    args->put_Handled(TRUE);
    if (uri)
      sender->Navigate(uri);
    CoTaskMemFree(uri);
    return S_OK;
  };
  webview->add_NewWindowRequested(
      Callback<ICoreWebView2NewWindowRequestedEventHandler>(newWindow).Get(), &token);

  webview->add_NavigationStarting(
      Callback<ICoreWebView2NavigationStartingEventHandler>(
          [self, view](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT
          {
            LPWSTR uri = nullptr;
            args->get_Uri(&uri);
            const std::string url = Take(uri);
            const auto it = self->m_views.find(view);
            if (it != self->m_views.end())
              it->second.mainFrameUrl = url;
            return S_OK;
          })
          .Get(),
      &token);

  webview->add_ScriptDialogOpening(
      Callback<ICoreWebView2ScriptDialogOpeningEventHandler>(
          [self, view](ICoreWebView2*, ICoreWebView2ScriptDialogOpeningEventArgs* args) -> HRESULT
          {
            self->OnScriptDialog(view, args);
            return S_OK;
          })
          .Get(),
      &token);

  webview->add_WebMessageReceived(
      Callback<ICoreWebView2WebMessageReceivedEventHandler>(
          [self, view](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT
          {
            LPWSTR message = nullptr;
            if (SUCCEEDED(args->TryGetWebMessageAsString(&message)))
              self->OnWebMessage(view, Take(message));
            return S_OK;
          })
          .Get(),
      &token);

  ComPtr<ICoreWebView2> core(webview);
  ComPtr<ICoreWebView2_22> webview22;
  core.As(&webview22);
  // the plain filter misses the requests of other origins' frames and of workers
  const auto filter =
      [&webview22, webview](const std::wstring& uri, COREWEBVIEW2_WEB_RESOURCE_CONTEXT context)
  {
    if (webview22)
      webview22->AddWebResourceRequestedFilterWithRequestSourceKinds(
          uri.c_str(), context, COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
    else
      webview->AddWebResourceRequestedFilter(uri.c_str(), context);
  };
  const View& opened = m_views.at(view);
  for (const std::string& scheme : opened.setup.ownedSchemes)
    filter(ToW(scheme + ":*"), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  if (m_filters.HasFilters(view))
    filter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  else if (opened.setup.documentRequests)
    filter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT);
  webview->add_WebResourceRequested(
      Callback<ICoreWebView2WebResourceRequestedEventHandler>(
          [self, view](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT
          {
            self->OnResourceRequested(view, args);
            return S_OK;
          })
          .Get(),
      &token);

  webview->add_ProcessFailed(
      Callback<ICoreWebView2ProcessFailedEventHandler>(
          [self, view](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT
          {
            COREWEBVIEW2_PROCESS_FAILED_KIND kind;
            args->get_ProcessFailedKind(&kind);
            if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED)
            {
              self->ForgetView(view);
              self->Notify([view](IWebBackendObserver& observer) { observer.OnViewClosed(view); });
            }
            else if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED)
              self->Notify([view](IWebBackendObserver& observer)
                           { observer.OnViewUnavailable(view, "the page's process ended"); });
            return S_OK;
          })
          .Get(),
      &token);
}

void CWebBackendWin32State::OnScriptDialog(WebViewId view,
                                           ICoreWebView2ScriptDialogOpeningEventArgs* args)
{
  const auto it = m_views.find(view);
  COREWEBVIEW2_SCRIPT_DIALOG_KIND kind;
  LPWSTR message = nullptr;
  args->get_Kind(&kind);
  args->get_Message(&message);
  const std::string text = Take(message);
  if (it == m_views.end() || kind != COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT ||
      it->second.setup.pageRequestPrompt.empty() || text != it->second.setup.pageRequestPrompt)
  {
    // a page shown on a TV gets no dialogs of its own
    args->Accept();
    return;
  }

  LPWSTR defaultText = nullptr;
  LPWSTR uri = nullptr;
  LPWSTR source = nullptr;
  args->get_DefaultText(&defaultText);
  args->get_Uri(&uri);
  it->second.webview->get_Source(&source);
  const std::string body = Take(defaultText);
  const std::string documentUri = Take(uri);
  const std::string sourceUri = Take(source);
  std::optional<WebTextField> field;
  // the text field reports of TextFocusReportScript() come from every frame
  if (body.size() <= MAX_PAGE_REQUEST_BYTES &&
      !OfDocumentOrigin(documentUri, sourceUri, it->second.setup.ownedSchemes) &&
      !ParseTextFocusReport(body, field))
  {
    args->put_ResultText(L"");
    args->Accept();
    return;
  }

  Pending pending;
  pending.dialog = args;
  if (FAILED(args->GetDeferral(&pending.deferral)))
    return;
  const WebRequestId request = NextRequest();
  it->second.requests.emplace(request, std::move(pending));
  Notify([view, request, body](IWebBackendObserver& observer)
         { observer.OnViewPageRequest(view, request, body); });
}

void CWebBackendWin32State::OnResourceRequested(WebViewId view,
                                                ICoreWebView2WebResourceRequestedEventArgs* args)
{
  const auto it = m_views.find(view);
  ComPtr<ICoreWebView2WebResourceRequest> request;
  COREWEBVIEW2_WEB_RESOURCE_CONTEXT context;
  LPWSTR uri = nullptr;
  if (it == m_views.end() || FAILED(args->get_Request(&request)))
    return;
  request->get_Uri(&uri);
  args->get_ResourceContext(&context);
  const std::string url = Take(uri);
  View& opened = it->second;

  const size_t colon = url.find(':');
  const std::string scheme = colon == std::string::npos ? std::string() : url.substr(0, colon);
  const bool owned =
      std::ranges::find(opened.setup.ownedSchemes, scheme) != opened.setup.ownedSchemes.end();
  const bool mainFrameDocument =
      context == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT && url == opened.mainFrameUrl;

  if (!owned && m_filters.HasFilters(view))
  {
    ContentLoad load;
    load.url = url;
    load.topUrl = opened.mainFrameUrl;
    load.types = ResourceTypesOf(context, mainFrameDocument);
    ComPtr<ICoreWebView2WebResourceResponse> blocked;
    if (m_filters.Blocks(view, load) && SUCCEEDED(m_environment->CreateWebResourceResponse(
                                            nullptr, 403, L"Blocked", L"", &blocked)))
    {
      args->put_Response(blocked.Get());
      return;
    }
  }

  Pending pending;
  pending.resource = args;
  if (owned)
  {
    if (FAILED(args->GetDeferral(&pending.deferral)))
      return;
    const WebRequestId id = NextRequest();
    opened.requests.emplace(id, std::move(pending));
    Notify([view, id, url](IWebBackendObserver& observer)
           { observer.OnViewResourceRequest(view, id, url); });
    return;
  }
  if (!opened.setup.documentRequests || !mainFrameDocument)
    return;

  ComPtr<ICoreWebView2_2> webview2;
  ComPtr<ICoreWebView2CookieManager> cookies;
  if (FAILED(opened.webview.As(&webview2)) || FAILED(webview2->get_CookieManager(&cookies)) ||
      FAILED(args->GetDeferral(&pending.deferral)))
    return;
  const WebRequestId id = NextRequest();
  opened.requests.emplace(id, std::move(pending));
  const auto self = shared_from_this();
  // WebView2 adds the cookies to the request only after this event, so they are read here
  cookies->GetCookies(
      ToW(url).c_str(),
      Callback<ICoreWebView2GetCookiesCompletedHandler>(
          [self, view, id, url](HRESULT result, ICoreWebView2CookieList* list) -> HRESULT
          {
            WebDocumentRequest document;
            document.url = url;
            UINT count = 0;
            if (SUCCEEDED(result) && list && SUCCEEDED(list->get_Count(&count)))
            {
              for (UINT i = 0; i < count; ++i)
              {
                ComPtr<ICoreWebView2Cookie> cookie;
                LPWSTR name = nullptr;
                LPWSTR value = nullptr;
                if (FAILED(list->GetValueAtIndex(i, &cookie)))
                  continue;
                cookie->get_Name(&name);
                cookie->get_Value(&value);
                if (!document.cookies.empty())
                  document.cookies += "; ";
                document.cookies += Take(name) + "=" + Take(value);
              }
            }
            self->Notify([view, id, document](IWebBackendObserver& observer)
                         { observer.OnViewDocumentRequest(view, id, document); });
            return S_OK;
          })
          .Get());
}

void CWebBackendWin32State::ViewExit(WebViewId view)
{
  const auto it = m_views.find(view);
  // once until the next LoadUrl()
  if (it == m_views.end() || std::exchange(it->second.exitSent, true))
    return;
  Notify([view](IWebBackendObserver& observer) { observer.OnViewExit(view); });
}

void CWebBackendWin32State::OnWebMessage(WebViewId view, const std::string& message)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return;
  if (message == EXIT_MESSAGE)
  {
    ViewExit(view);
    return;
  }
  if (!message.starts_with(MEDIA_MESSAGE_PREFIX))
    return;
  if (it->second.media.Take(std::string_view(message).substr(MEDIA_MESSAGE_PREFIX.size())))
    Notify([view, state = it->second.media.State()](IWebBackendObserver& observer)
           { observer.OnViewMediaState(view, state); });
}

void CWebBackendWin32State::CloseView(WebViewId view)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return;
  ShowView(view, nullptr);
  if (it->second.controller)
    it->second.controller->Close();
  ForgetView(view);
  Notify([view](IWebBackendObserver& observer) { observer.OnViewClosed(view); });
}

void CWebBackendWin32State::ForgetView(WebViewId view)
{
  const auto it = m_views.find(view);
  if (it != m_views.end())
  {
    for (auto& [id, pending] : it->second.requests)
    {
      if (pending.dialog)
        pending.dialog->Accept();
      pending.deferral->Complete();
    }
    if (it->second.layer)
      it->second.layer->SetNativeView(NativeViewKind::DCOMP_VISUAL, nullptr, nullptr);
    m_views.erase(it);
  }
  std::erase(m_waitingViews, view);
  m_filters.RemoveView(view);
  std::unique_lock lock(m_section);
  m_sizes.erase(view);
  m_pointerAreas.erase(view);
  if (m_shownView == view)
    m_shownView = INVALID_WEB_VIEW;
}

void CWebBackendWin32State::ShowView(WebViewId view, std::shared_ptr<IPageLayer> layer)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !it->second.composition)
    return;
  View& shown = it->second;

  if (shown.layer && shown.layer != layer)
  {
    shown.composition->put_RootVisualTarget(nullptr);
    shown.layer->SetNativeView(NativeViewKind::DCOMP_VISUAL, nullptr, nullptr);
    shown.container = nullptr;
  }
  shown.layer = std::move(layer);
  if (shown.layer)
  {
    shown.container = shown.layer->GetNativeContainer(NativeViewKind::DCOMP_VISUAL);
    auto* visual = static_cast<IDCompositionVisual*>(shown.container);
    if (!visual || FAILED(shown.composition->put_RootVisualTarget(visual)))
    {
      CLog::Log(LOGERROR, "CWebBackendWin32: the page layer holds no visual for view {}", view);
      shown.layer.reset();
      shown.container = nullptr;
      return;
    }
    shown.layer->SetNativeView(NativeViewKind::DCOMP_VISUAL, shown.container, nullptr);
  }
  shown.controller->put_IsVisible(shown.layer ? TRUE : FALSE);

  std::unique_lock lock(m_section);
  if (shown.layer)
    m_shownView = view;
  else if (m_shownView == view)
    m_shownView = INVALID_WEB_VIEW;
}

// A page is laid out at the size of Kodi's window, which the page layer scales into its place.
// WebView2 multiplies the zoom by the display's scale, which a viewport's zoom takes out again.
void CWebBackendWin32State::FitView(WebViewId view)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !it->second.controller)
    return;
  View& fitted = it->second;

  double scale = 1.0;
  ComPtr<ICoreWebView2Controller3> controller3;
  if (FAILED(fitted.controller.As(&controller3)) ||
      FAILED(controller3->get_RasterizationScale(&scale)))
    scale = 1.0;
  const CSize size = m_host->GetWindowSize();
  {
    std::unique_lock lock(m_section);
    const auto known = m_sizes.find(view);
    if (known != m_sizes.end() && known->second == size && fitted.scale == scale)
      return;
    m_sizes[view] = size;
  }
  fitted.scale = scale;

  const RECT bounds = {0, 0, static_cast<LONG>(size.Width()), static_cast<LONG>(size.Height())};
  double zoom = 1.0;
  if (fitted.setup.viewportWidth > 0 && fitted.setup.viewportHeight > 0)
    zoom = std::min(size.Width() / fitted.setup.viewportWidth,
                    size.Height() / fitted.setup.viewportHeight) /
           scale;
  fitted.controller->SetBoundsAndZoomFactor(bounds, zoom);
}

void CWebBackendWin32State::LoadUrl(WebViewId view, const std::string& url)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !it->second.webview)
    return;
  View& opened = it->second;
  opened.exitSent = false;
  if (opened.setup.loadHeaders.empty())
  {
    opened.webview->Navigate(ToW(url).c_str());
    return;
  }

  std::string headers;
  for (const auto& [name, value] : opened.setup.loadHeaders)
    headers += name + ": " + value + "\r\n";
  ComPtr<ICoreWebView2Environment2> environment;
  ComPtr<ICoreWebView2WebResourceRequest> request;
  ComPtr<ICoreWebView2_2> webview;
  if (SUCCEEDED(m_environment.As(&environment)) && SUCCEEDED(opened.webview.As(&webview)) &&
      SUCCEEDED(environment->CreateWebResourceRequest(ToW(url).c_str(), L"GET", nullptr,
                                                      ToW(headers).c_str(), &request)))
    webview->NavigateWithWebResourceRequest(request.Get());
  else
    opened.webview->Navigate(ToW(url).c_str());
}

void CWebBackendWin32State::Navigate(WebViewId view, WebNavigation navigation)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !it->second.webview)
    return;
  switch (navigation)
  {
    case WebNavigation::BACK:
      it->second.webview->GoBack();
      break;
    case WebNavigation::FORWARD:
      it->second.webview->GoForward();
      break;
    case WebNavigation::RELOAD:
      it->second.webview->Reload();
      break;
  }
}

void CWebBackendWin32State::RunScript(WebViewId view, const std::string& script)
{
  const auto it = m_views.find(view);
  if (it != m_views.end() && it->second.webview)
    it->second.webview->ExecuteScript(ToW(script).c_str(), nullptr);
}

void CWebBackendWin32State::SendKey(WebViewId view, std::wstring parameters)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !it->second.webview)
    return;
  it->second.keys.push_back(std::move(parameters));
  if (!it->second.keySending)
    SendNextKey(view);
}

void CWebBackendWin32State::SendNextKey(WebViewId view)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return;
  View& opened = it->second;
  if (opened.keys.empty())
  {
    opened.keySending = false;
    return;
  }
  opened.keySending = true;
  const std::wstring parameters = std::move(opened.keys.front());
  opened.keys.pop_front();
  const auto self = shared_from_this();
  // the protocol's calls may complete out of order, so each key waits for the one before
  const HRESULT result = opened.webview->CallDevToolsProtocolMethod(
      L"Input.dispatchKeyEvent", parameters.c_str(),
      Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
          [self, view](HRESULT, LPCWSTR) -> HRESULT
          {
            self->SendNextKey(view);
            return S_OK;
          })
          .Get());
  if (FAILED(result))
    opened.keySending = false;
}

void CWebBackendWin32State::SendMouse(WebViewId view,
                                      COREWEBVIEW2_MOUSE_EVENT_KIND kind,
                                      UINT32 data,
                                      const CPoint& at)
{
  const auto it = m_views.find(view);
  if (it == m_views.end() || !it->second.composition)
    return;
  const POINT point = {static_cast<LONG>(std::lround(at.x)), static_cast<LONG>(std::lround(at.y))};
  it->second.composition->SendMouseInput(kind, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_NONE, data,
                                         point);
}

void CWebBackendWin32State::AnswerPageRequest(WebViewId view,
                                              WebRequestId request,
                                              const std::string& answer)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return;
  const auto pending = it->second.requests.find(request);
  if (pending == it->second.requests.end() || !pending->second.dialog)
    return;
  pending->second.dialog->put_ResultText(ToW(answer).c_str());
  pending->second.dialog->Accept();
  pending->second.deferral->Complete();
  it->second.requests.erase(pending);
}

void CWebBackendWin32State::AnswerDocumentRequest(WebViewId view,
                                                  WebRequestId request,
                                                  const std::optional<WebDocument>& document)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return;
  const auto pending = it->second.requests.find(request);
  if (pending == it->second.requests.end() || !pending->second.resource)
    return;
  if (document)
  {
    std::wstring headers = ContentType(document->mimeType, document->charset);
    for (const std::string& cookie : document->setCookies)
      headers += L"\r\nSet-Cookie: " + ToW(cookie);
    ComPtr<ICoreWebView2WebResourceResponse> response;
    if (SUCCEEDED(m_environment->CreateWebResourceResponse(StreamOf(document->body).Get(), 200,
                                                           L"OK", headers.c_str(), &response)))
      pending->second.resource->put_Response(response.Get());
  }
  pending->second.deferral->Complete();
  it->second.requests.erase(pending);
}

void CWebBackendWin32State::AnswerResourceRequest(WebViewId view,
                                                  WebRequestId request,
                                                  const std::optional<WebResource>& resource)
{
  const auto it = m_views.find(view);
  if (it == m_views.end())
    return;
  const auto pending = it->second.requests.find(request);
  if (pending == it->second.requests.end() || !pending->second.resource)
    return;
  ComPtr<ICoreWebView2WebResourceResponse> response;
  HRESULT result;
  if (resource)
  {
    std::wstring headers = ContentType(resource->mimeType, resource->charset);
    if (resource->noStore)
      headers += L"\r\nCache-Control: no-store";
    result = m_environment->CreateWebResourceResponse(StreamOf(resource->body).Get(), 200, L"OK",
                                                      headers.c_str(), &response);
  }
  else
    result = m_environment->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", &response);
  if (SUCCEEDED(result))
    pending->second.resource->put_Response(response.Get());
  pending->second.deferral->Complete();
  it->second.requests.erase(pending);
}

void CWebBackendWin32State::ClearStorage(const std::string& profile)
{
  if (!m_environment)
  {
    std::unique_lock lock(m_section);
    if (m_engine == EngineState::FAILED)
    {
      CLog::Log(LOGERROR, "CWebBackendWin32: storage of '{}' not cleared, WebView2 did not start",
                profile);
      return;
    }
    lock.unlock();
    // WebView2 keeps the profile's data, so it is started for the clear
    m_waitingClears.push_back(profile);
    StartEngine();
    return;
  }

  ComPtr<ICoreWebView2Environment10> environment;
  ComPtr<ICoreWebView2ControllerOptions> options;
  if (FAILED(m_environment.As(&environment)) ||
      FAILED(environment->CreateCoreWebView2ControllerOptions(&options)))
  {
    Notify([profile](IWebBackendObserver& observer) { observer.OnStorageCleared(profile); });
    return;
  }
  // a profile is reached through a view of it only
  options->put_ProfileName(ProfileNameOf(profile).c_str());
  const auto self = shared_from_this();
  const auto cleared = [self, profile](HRESULT result) -> HRESULT
  {
    CLog::Log(LOGDEBUG, "CWebBackendWin32: storage of '{}' cleared (0x{:08x})", profile,
              static_cast<unsigned long>(result));
    const auto it = self->m_clearing.find(profile);
    if (it != self->m_clearing.end())
    {
      it->second->Close();
      self->m_clearing.erase(it);
    }
    self->Notify([profile](IWebBackendObserver& observer) { observer.OnStorageCleared(profile); });
    return S_OK;
  };
  const auto created = [self, profile, cleared](HRESULT result,
                                                ICoreWebView2Controller* controller) -> HRESULT
  {
    ComPtr<ICoreWebView2> webview;
    ComPtr<ICoreWebView2_13> webview13;
    ComPtr<ICoreWebView2Profile> found;
    ComPtr<ICoreWebView2Profile2> clearable;
    if (FAILED(result) || !controller || FAILED(controller->get_CoreWebView2(&webview)) ||
        FAILED(webview.As(&webview13)) || FAILED(webview13->get_Profile(&found)) ||
        FAILED(found.As(&clearable)))
    {
      CLog::Log(LOGERROR, "CWebBackendWin32: storage of '{}' not reached (0x{:08x})", profile,
                static_cast<unsigned long>(result));
      if (controller)
        controller->Close();
      self->Notify([profile](IWebBackendObserver& observer)
                   { observer.OnStorageCleared(profile); });
      return S_OK;
    }
    self->SetBrowserRunning(true);
    self->m_clearing[profile] = controller;
    clearable->ClearBrowsingDataAll(
        Callback<ICoreWebView2ClearBrowsingDataCompletedHandler>(cleared).Get());
    return S_OK;
  };
  environment->CreateCoreWebView2ControllerWithOptions(
      m_host->GetWindow(), options.Get(),
      Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(created).Get());
}

void CWebBackendWin32State::EndEngine()
{
  std::vector<WebViewId> open;
  for (const auto& [view, opened] : m_views)
    open.push_back(view);
  for (const WebViewId view : open)
    CloseView(view);
  for (auto& [profile, controller] : std::exchange(m_clearing, {}))
    controller->Close();
  std::unique_lock lock(m_section);
  if (m_browserRunning)
    m_exiting = std::move(m_environment);
  m_environment.Reset();
  m_engine = EngineState::STOPPED;
}

CWebBackendWin32::CWebBackendWin32(std::unique_ptr<IWebBackendWin32Host> host)
  : m_state(std::make_shared<CWebBackendWin32State>(std::move(host)))
{
}

CWebBackendWin32::~CWebBackendWin32() = default;

bool CWebBackendWin32::IsRuntimeInstalled()
{
  const HMODULE loader = LoadLibraryW(LOADER);
  const bool installed = !InstalledRuntime(loader).empty();
  if (loader)
    FreeLibrary(loader);
  return installed;
}

bool CWebBackendWin32::Start(IWebBackendObserver& observer)
{
  if (!m_state->StartThreads(observer))
    return false;
  m_state->Host().AttachInput(*this, *this);
  return true;
}

void CWebBackendWin32::Stop()
{
  m_state->Host().DetachInput(*this, *this);
  StopEngine();
  m_state->StopThreads();
}

bool CWebBackendWin32::HasCapability(WebCapability capability) const
{
  switch (capability)
  {
    case WebCapability::STORAGE_PROFILES:
    case WebCapability::INPUT_FROM_KODI:
    case WebCapability::PLATFORM_KEY_SYSTEMS:
      return true;
    case WebCapability::CDM_FROM_KODI:
    case WebCapability::VIDEO_LAYER:
    case WebCapability::SOFTWARE_DECODING_CHOICE:
    case WebCapability::UPLINK:
    case WebCapability::TEXT_ENTRY_IN_ANY_FRAME:
      return false;
    case WebCapability::AUDIO_THROUGH_KODI:
      // WebView2 plays pages' audio through the system mixer
      return false;
  }
  return false;
}

std::vector<WebKeySystem> CWebBackendWin32::GetPlatformKeySystems() const
{
  // PlayReady's hardware level is not offered on every machine and is not named here
  return {{KEY_SYSTEM_WIDEVINE, "SW_SECURE_DECODE"},
          {KEY_SYSTEM_PLAYREADY, ""},
          {KEY_SYSTEM_CLEARKEY, ""}};
}

KODI::WINDOWING::PageSource CWebBackendWin32::GetPageSource() const
{
  return {NativeViewKind::DCOMP_VISUAL, {}};
}

std::string CWebBackendWin32::GetEngineProduct() const
{
  std::string version = m_state->EngineVersion();
  version = version.substr(0, version.find('.'));
  if (version.empty())
    return "AppleWebKit/537.36 (KHTML, like Gecko)";
  return "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" + version + ".0.0.0 Safari/537.36 Edg/" +
         version + ".0.0.0";
}

void CWebBackendWin32::PrepareEngine(CEvent* cancel)
{
  const auto state = m_state;
  state->Post([state] { state->StartEngine(); });
  if (cancel)
    state->AwaitEngineState();
}

void CWebBackendWin32::AwaitEngine(CEvent& cancel)
{
  PrepareEngine(&cancel);
}

void CWebBackendWin32::StopEngine()
{
  const auto state = m_state;
  state->Run([state] { state->EndEngine(); });
  state->AwaitBrowserExit();
}

void CWebBackendWin32::OpenView(WebViewId view, const WebViewSetup& setup)
{
  const auto state = m_state;
  state->Post([state, view, setup] { state->OpenView(view, setup); });
}

void CWebBackendWin32::CloseView(WebViewId view)
{
  const auto state = m_state;
  state->Post([state, view] { state->CloseView(view); });
}

void CWebBackendWin32::SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer)
{
  const auto state = m_state;
  state->Post([state, view, layer] { state->ShowView(view, layer); });
}

void CWebBackendWin32::SetViewPointerArea(WebViewId view, const std::optional<CRect>& area)
{
  m_state->SetPointerArea(view, area);
}

// Kodi places the page again whenever its window changes size.
void CWebBackendWin32::SetViewPageRect(WebViewId view, const CRect& screenPixels)
{
  const auto state = m_state;
  state->Post([state, view] { state->FitView(view); });
}

bool CWebBackendWin32::GetViewSize(WebViewId view, float& width, float& height) const
{
  const CSize size = m_state->ViewSize(view);
  width = size.Width();
  height = size.Height();
  return width > 0 && height > 0;
}

void CWebBackendWin32::LoadUrl(WebViewId view, const std::string& url)
{
  const auto state = m_state;
  state->Post([state, view, url] { state->LoadUrl(view, url); });
}

void CWebBackendWin32::Navigate(WebViewId view, WebNavigation navigation)
{
  const auto state = m_state;
  state->Post([state, view, navigation] { state->Navigate(view, navigation); });
}

void CWebBackendWin32::RunScript(WebViewId view, const std::string& script)
{
  const auto state = m_state;
  state->Post([state, view, script] { state->RunScript(view, script); });
}

void CWebBackendWin32::SendKey(WebViewId view, WebRemoteKey key, bool down)
{
  const std::optional<DomKey> dom = DomKeyOf(key);
  if (!dom)
    return;
  const auto state = m_state;
  std::wstring parameters =
      KeyEventParameters(dom->key, dom->code, dom->virtualKey, dom->text ? dom->text : "", down);
  state->Post([state, view, parameters = std::move(parameters)]
              { state->SendKey(view, parameters); });
}

void CWebBackendWin32::AnswerPageRequest(WebViewId view,
                                         WebRequestId request,
                                         const std::string& answer)
{
  const auto state = m_state;
  state->Post([state, view, request, answer] { state->AnswerPageRequest(view, request, answer); });
}

void CWebBackendWin32::AnswerDocumentRequest(WebViewId view,
                                             WebRequestId request,
                                             const std::optional<WebDocument>& document)
{
  const auto state = m_state;
  state->Post([state, view, request, document]
              { state->AnswerDocumentRequest(view, request, document); });
}

void CWebBackendWin32::AnswerResourceRequest(WebViewId view,
                                             WebRequestId request,
                                             const std::optional<WebResource>& resource)
{
  const auto state = m_state;
  state->Post([state, view, request, resource]
              { state->AnswerResourceRequest(view, request, resource); });
}

void CWebBackendWin32::ClearStorage(const std::string& profile)
{
  const auto state = m_state;
  state->Post([state, profile] { state->ClearStorage(profile); });
}

void CWebBackendWin32::SetContentFilterList(const std::string& name, const std::string& file)
{
  std::vector<WebViewId> created;
  const bool prepared = m_state->m_filters.SetList(name, file, created);
  if (!file.empty())
    m_state->Notify([name, prepared](IWebBackendObserver& observer)
                    { observer.OnContentFilterListPrepared(name, prepared); });
  for (const WebViewId view : created)
    m_state->Notify([view](IWebBackendObserver& observer) { observer.OnViewCreated(view); });
}

bool CWebBackendWin32::OnKeyboardEvent(const XBMC_keysym& keysym, const CKey& key, bool pressed)
{
  std::set<uint32_t>& viewKeys = m_state->m_viewKeys;
  std::optional<XBMC_keysym>& keptKey = m_state->m_keptKey;
  if (m_state->m_passingToKodi)
    return false;

  const WebViewId view = m_state->ShownView();
  if (view != m_state->m_keyView)
  {
    m_state->m_keyView = view;
    viewKeys.clear();
    keptKey.reset();
  }
  if (view == INVALID_WEB_VIEW)
    return false;
  const uint32_t code = keysym.scancode & KEY_CODE_BITS;
  if (!pressed && viewKeys.erase(code) == 0)
    return false;
  const bool repeat = pressed && !viewKeys.insert(code).second;
  const bool keptKeyAgain = keptKey && (keptKey->scancode & KEY_CODE_BITS) == code;

  std::optional<XBMC_keysym> kept;
  if (!pressed && keptKeyAgain)
    kept = std::exchange(keptKey, std::nullopt);
  // the repeats of Kodi's keyboard tell a long press, by Kodi's own hold time
  if (repeat && keptKeyAgain && (key.GetModifiers() & CKey::MODIFIER_LONG))
  {
    keptKey.reset();
    m_state->KeyHeld(view);
  }

  WebKey webKey;
  webKey.code = static_cast<int>(code);
  webKey.keysym = keysym;
  webKey.combination = (keysym.mod & COMBINATION_MODIFIERS) != 0;
  webKey.text = CWebKeyRouter::TypesText(keysym);

  const auto state = m_state;
  switch (m_state->Key(view, webKey, pressed, repeat))
  {
    case WebKeyTarget::HOLD:
      keptKey = keysym;
      return true;
    case WebKeyTarget::NONE:
      return true;
    case WebKeyTarget::PAGE:
      if (kept)
        state->Post([state, view, parameters = KeyEventParameters(*kept, true)]
                    { state->SendKey(view, parameters); });
      state->Post([state, view, parameters = KeyEventParameters(keysym, pressed)]
                  { state->SendKey(view, parameters); });
      return true;
    case WebKeyTarget::KODI:
      if (kept)
      {
        m_state->m_passingToKodi = true;
        m_state->Host().PassKeyToKodi(*kept);
        m_state->m_passingToKodi = false;
      }
      return false;
  }
  return false;
}

bool CWebBackendWin32::OnPosition(int x, int y)
{
  const WebViewId view = m_state->ShownView();
  const std::optional<CRect> area = m_state->PointerArea(view);
  if (view == INVALID_WEB_VIEW || !area)
    return false;
  const CSize size = m_state->ViewSize(view);
  const WebViewPoint point = WebViewPointAt(*area, size.Width(), size.Height(),
                                            CPoint(static_cast<float>(x), static_cast<float>(y)));
  const COREWEBVIEW2_MOUSE_EVENT_KIND kind =
      point.inside ? COREWEBVIEW2_MOUSE_EVENT_KIND_MOVE : COREWEBVIEW2_MOUSE_EVENT_KIND_LEAVE;
  const auto state = m_state;
  state->Post([state, view, kind, point] { state->SendMouse(view, kind, 0, point.point); });
  // Kodi draws the pointer, so the motion goes on to it
  return false;
}

bool CWebBackendWin32::OnButtonPress(MOUSE::BUTTON_ID button)
{
  const WebViewId view = m_state->ShownView();
  const std::optional<CRect> area = m_state->PointerArea(view);
  if (view == INVALID_WEB_VIEW || !area)
    return false;
  const CSize size = m_state->ViewSize(view);
  const WebViewPoint point =
      WebViewPointAt(*area, size.Width(), size.Height(), m_state->Host().GetMousePosition());
  m_state->ViewInput(view);
  // a press beside the page in its area of the screen is the page's and goes nowhere
  if (!point.inside)
    return true;

  COREWEBVIEW2_MOUSE_EVENT_KIND kind;
  UINT32 data = 0;
  switch (button)
  {
    case MOUSE::BUTTON_ID::LEFT:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_DOWN;
      break;
    case MOUSE::BUTTON_ID::RIGHT:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_RIGHT_BUTTON_DOWN;
      break;
    case MOUSE::BUTTON_ID::MIDDLE:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_MIDDLE_BUTTON_DOWN;
      break;
    case MOUSE::BUTTON_ID::WHEEL_UP:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_WHEEL;
      data = WHEEL_DELTA;
      break;
    case MOUSE::BUTTON_ID::WHEEL_DOWN:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_WHEEL;
      data = static_cast<UINT32>(-WHEEL_DELTA);
      break;
    default:
      return false;
  }
  const auto state = m_state;
  state->Post([state, view, kind, data, point]
              { state->SendMouse(view, kind, data, point.point); });
  return true;
}

void CWebBackendWin32::OnButtonRelease(MOUSE::BUTTON_ID button)
{
  COREWEBVIEW2_MOUSE_EVENT_KIND kind;
  switch (button)
  {
    case MOUSE::BUTTON_ID::LEFT:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_UP;
      break;
    case MOUSE::BUTTON_ID::RIGHT:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_RIGHT_BUTTON_UP;
      break;
    case MOUSE::BUTTON_ID::MIDDLE:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_MIDDLE_BUTTON_UP;
      break;
    default:
      return;
  }
  const WebViewId view = m_state->ShownView();
  const std::optional<CRect> area = m_state->PointerArea(view);
  if (view == INVALID_WEB_VIEW || !area)
    return;
  const CSize size = m_state->ViewSize(view);
  const WebViewPoint point =
      WebViewPointAt(*area, size.Width(), size.Height(), m_state->Host().GetMousePosition());
  const auto state = m_state;
  state->Post([state, view, kind, point] { state->SendMouse(view, kind, 0, point.point); });
}
