/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebBackendOSX.h"

#include "ServiceBroker.h"
#include "input/keyboard/KeyboardTypes.h"
#include "threads/CriticalSection.h"
#include "threads/SharedSection.h"
#include "utils/Digest.h"
#include "utils/log.h"
#include "web/WebKeyRouter.h"
#include "web/WebMediaReports.h"
#include "windowing/WinSystem.h"
#include "windowing/osx/OpenGL/WinSystemOSXGL.h"
#include "windowing/osx/WinSystemOSX.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
// WebKit needs the Network framework types. <Network/Network.h> would resolve to
// xbmc/network/Network.h on a case-insensitive filesystem, so pull in a sub-header directly.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-W#warnings"
#import <Network/proxy_config.h>
#pragma clang diagnostic pop
#import <WebKit/WebKit.h>

using namespace KODI::WEB;

@class KodiWebView;

namespace KODI::WEB
{
/*!
 * What the backend and its views share. The observer is called on a serial queue, so that its
 * calls keep their order and may block; keys are answered at once on the main thread.
 */
class CWebBackendOSXState : public std::enable_shared_from_this<CWebBackendOSXState>
{
public:
  void SetObserver(IWebBackendObserver* observer)
  {
    std::unique_lock lock(m_observerSection);
    m_observer = observer;
  }

  void Notify(std::function<void(IWebBackendObserver&)> call)
  {
    const auto self = shared_from_this();
    dispatch_async(m_queue, ^{
      std::shared_lock lock(self->m_observerSection);
      if (self->m_observer)
        call(*self->m_observer);
    });
  }

  WebKeyTarget Key(WebViewId view, const WebKey& key, bool down, bool repeat)
  {
    std::shared_lock lock(m_observerSection);
    return m_observer ? m_observer->OnViewKey(view, key, down, repeat) : WebKeyTarget::KODI;
  }

  void KeyHeld(WebViewId view)
  {
    std::shared_lock lock(m_observerSection);
    if (m_observer)
      m_observer->OnViewKeyHeld(view);
  }

  void SetViewSize(WebViewId view, float width, float height)
  {
    std::unique_lock lock(m_sizeSection);
    m_sizes[view] = {width, height};
  }

  void ForgetViewSize(WebViewId view)
  {
    std::unique_lock lock(m_sizeSection);
    m_sizes.erase(view);
  }

  bool GetViewSize(WebViewId view, float& width, float& height) const
  {
    std::unique_lock lock(m_sizeSection);
    const auto it = m_sizes.find(view);
    if (it == m_sizes.end())
      return false;
    width = it->second.first;
    height = it->second.second;
    return width > 0 && height > 0;
  }

  // Main thread only. Views in the order they were opened; the last one gets the keys of Kodi's
  // window and shows the top layer.
  NSMutableArray<KodiWebView*>* m_views{[NSMutableArray new]};
  WKWebView* m_warmupView{nil};
  // Main thread only. Shared content filter lists by name: the identifier of the rules compiled
  // last, of the rules being compiled, and what waits for a list that is not compiled yet.
  std::map<std::string, std::string> m_ruleLists;
  std::map<std::string, std::string> m_ruleListsCompiling;
  std::map<std::string, std::vector<void (^)(WKContentRuleList*)>> m_ruleListWaiters;

private:
  CSharedSection m_observerSection;
  IWebBackendObserver* m_observer{nullptr};
  dispatch_queue_t m_queue{dispatch_queue_create("tv.kodi.web.observer", DISPATCH_QUEUE_SERIAL)};
  mutable CCriticalSection m_sizeSection;
  std::map<WebViewId, std::pair<float, float>> m_sizes;
};
} // namespace KODI::WEB

namespace
{
constexpr const char* ENGINE_PRODUCT = "AppleWebKit/605.1.15 (KHTML, like Gecko)";
//! The content world of the media reports: pages can neither see nor post to its handler
constexpr const char* MEDIA_REPORT_WORLD = "kodi-media";

constexpr NSEventMask POINTER_EVENTS =
    NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskRightMouseDown |
    NSEventMaskRightMouseUp | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp |
    NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDragged |
    NSEventMaskOtherMouseDragged | NSEventMaskScrollWheel | NSEventMaskGesture |
    NSEventMaskMagnify | NSEventMaskSwipe | NSEventMaskRotate | NSEventMaskSmartMagnify;

NSString* const NAVIGATION_KEY_PATHS[] = {@"URL", @"title", @"canGoBack", @"canGoForward"};
int g_navigationContext = 0;

// Main thread only: the started backend, and whether a key event is on its way to Kodi's window
// from a view, which Kodi's window then must not offer to a view again.
std::weak_ptr<CWebBackendOSXState> g_state;
bool g_passingToKodi = false;

NSString* ToNSString(const std::string& text)
{
  return [[NSString alloc] initWithBytes:text.data()
                                  length:text.size()
                                encoding:NSUTF8StringEncoding]
             ?: @"";
}

std::string ToString(NSString* text)
{
  return text.UTF8String ?: "";
}

void RunOnMainThread(void (^block)())
{
  if (NSThread.isMainThread)
    block();
  else
    dispatch_sync(dispatch_get_main_queue(), block);
}

// All views share one process pool, so a warmed up web content process serves the first view as
// well.
WKProcessPool* ProcessPool()
{
  static WKProcessPool* pool = [WKProcessPool new];
  return pool;
}

// WebKit names a persistent store by UUID.
NSUUID* DataStoreIdentifier(const std::string& storageProfile)
{
  const std::string key = StorageProfileKey(storageProfile);
  uuid_t bytes;
  std::memcpy(bytes, key.data(), sizeof(bytes));
  return [[NSUUID alloc] initWithUUIDBytes:bytes];
}

WKWebsiteDataStore* DataStoreFor(const std::string& storageProfile)
{
  if (@available(macOS 14.0, *))
    return [WKWebsiteDataStore dataStoreForIdentifier:DataStoreIdentifier(storageProfile)];
  return WKWebsiteDataStore.defaultDataStore;
}

WKUserScript* DocumentStartScript(NSString* source, bool allFrames)
{
  return [[WKUserScript alloc] initWithSource:source
                                injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                             forMainFrameOnly:!allFrames];
}

std::string CookieHeader(NSArray<NSHTTPCookie*>* cookies, NSURL* url)
{
  NSHTTPCookieStorage* jar =
      NSURLSessionConfiguration.ephemeralSessionConfiguration.HTTPCookieStorage;
  for (NSHTTPCookie* cookie in cookies)
    [jar setCookie:cookie];
  return ToString([NSHTTPCookie requestHeaderFieldsWithCookies:[jar cookiesForURL:url]][@"Cookie"]);
}

struct MacKey
{
  unsigned short keyCode;
  unichar character;
};

std::optional<MacKey> MacKeyOf(WebRemoteKey key)
{
  switch (key)
  {
    case WebRemoteKey::LEFT:
      return MacKey{kVK_LeftArrow, NSLeftArrowFunctionKey};
    case WebRemoteKey::RIGHT:
      return MacKey{kVK_RightArrow, NSRightArrowFunctionKey};
    case WebRemoteKey::UP:
      return MacKey{kVK_UpArrow, NSUpArrowFunctionKey};
    case WebRemoteKey::DOWN:
      return MacKey{kVK_DownArrow, NSDownArrowFunctionKey};
    case WebRemoteKey::ENTER:
      return MacKey{kVK_Return, NSCarriageReturnCharacter};
    case WebRemoteKey::BACK:
      return MacKey{kVK_Escape, u'\x1b'};
    case WebRemoteKey::PAGE_UP:
      return MacKey{kVK_PageUp, NSPageUpFunctionKey};
    case WebRemoteKey::PAGE_DOWN:
      return MacKey{kVK_PageDown, NSPageDownFunctionKey};
    case WebRemoteKey::DIGIT_0:
      return MacKey{kVK_ANSI_0, u'0'};
    case WebRemoteKey::DIGIT_1:
      return MacKey{kVK_ANSI_1, u'1'};
    case WebRemoteKey::DIGIT_2:
      return MacKey{kVK_ANSI_2, u'2'};
    case WebRemoteKey::DIGIT_3:
      return MacKey{kVK_ANSI_3, u'3'};
    case WebRemoteKey::DIGIT_4:
      return MacKey{kVK_ANSI_4, u'4'};
    case WebRemoteKey::DIGIT_5:
      return MacKey{kVK_ANSI_5, u'5'};
    case WebRemoteKey::DIGIT_6:
      return MacKey{kVK_ANSI_6, u'6'};
    case WebRemoteKey::DIGIT_7:
      return MacKey{kVK_ANSI_7, u'7'};
    case WebRemoteKey::DIGIT_8:
      return MacKey{kVK_ANSI_8, u'8'};
    case WebRemoteKey::DIGIT_9:
      return MacKey{kVK_ANSI_9, u'9'};
    default:
      return {};
  }
}

XBMC_keysym KeysymFor(NSEvent* event)
{
  auto* winSystem = dynamic_cast<CWinSystemOSX*>(CServiceBroker::GetWinSystem());
  return winSystem ? winSystem->TranslateKeyEvent(event) : XBMC_keysym{};
}

void SetTopLayerSink(NSView* view)
{
  auto* winSystem = dynamic_cast<CWinSystemOSXGL*>(CServiceBroker::GetWinSystem());
  if (!winSystem)
    return;

  if (!view)
  {
    winSystem->SetTopLayerSink({});
    return;
  }

  __weak NSView* topLayerView = view;
  winSystem->SetTopLayerSink(
      [topLayerView](IOSurfaceRef surface)
      {
        id contents = (__bridge id)surface;
        dispatch_async(dispatch_get_main_queue(), ^{
          topLayerView.layer.contents = contents;
        });
      });
}
} // unnamed namespace

/*!
 * A main-frame document the view's owner was asked for, with the decision WebKit waits for.
 */
@interface KodiWebDocumentRequest : NSObject
@property(nonatomic, strong) NSURL* url;
@property(nonatomic, copy) void (^decide)(WKNavigationResponsePolicy);
@end

@implementation KodiWebDocumentRequest
@end

@interface KodiWebView : NSObject <WKUIDelegate, WKNavigationDelegate>
@property(nonatomic, readonly) WebViewId viewId;
@property(nonatomic, strong) NSWindow* parent;
@property(nonatomic, strong) NSWindow* window;
@property(nonatomic, strong) WKWebView* webView;
@property(nonatomic, strong) NSView* topLayerView;

- (instancetype)initWithState:(const std::shared_ptr<CWebBackendOSXState>&)state
                         view:(WebViewId)view
                        setup:(const WebViewSetup&)setup
                       parent:(NSWindow*)parent;
- (void)close;
- (void)loadUrl:(NSString*)url;
- (void)navigate:(WebNavigation)navigation;
- (void)runScript:(NSString*)script;
- (void)setVisible:(BOOL)visible;
- (BOOL)handleKeyEvent:(NSEvent*)event;
- (void)pointerInput;
- (void)sendKey:(MacKey)key down:(BOOL)down;
- (void)passKeyEventToKodi:(NSEvent*)event;
- (void)mediaReport:(NSString*)report;
- (void)startResourceRequest:(id<WKURLSchemeTask>)task;
- (void)stopResourceRequest:(id<WKURLSchemeTask>)task;
- (void)answerPageRequest:(WebRequestId)request answer:(NSString*)answer;
- (void)answerDocumentRequest:(WebRequestId)request
                     document:(const std::optional<WebDocument>&)document;
- (void)answerResourceRequest:(WebRequestId)request
                     resource:(const std::optional<KODI::WEB::WebResource>&)resource;
@end

/*!
 * Takes the media reports and the requests of owned schemes for a view.
 * Held by WebKit, so it refers to the view weakly.
 */
@interface KodiWebViewHandler : NSObject <WKScriptMessageHandler, WKURLSchemeHandler>
@property(nonatomic, weak) KodiWebView* owner;
@end

@implementation KodiWebViewHandler

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message
{
  if ([message.name isEqualToString:@(MEDIA_REPORT_HANDLER)] &&
      [message.body isKindOfClass:NSString.class])
    [self.owner mediaReport:message.body];
}

- (void)webView:(WKWebView*)webView startURLSchemeTask:(id<WKURLSchemeTask>)task
{
  KodiWebView* owner = self.owner;
  if (!owner)
  {
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain
                                               code:NSURLErrorCancelled
                                           userInfo:nil]];
    return;
  }
  [owner startResourceRequest:task];
}

- (void)webView:(WKWebView*)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task
{
  [self.owner stopResourceRequest:task];
}

@end

/*!
 * Window of a view. It is the key window while the view is shown, so that the page is active and
 * shows its focus. Keys the view does not take go on to Kodi's window.
 */
@interface KodiWebWindow : NSWindow
@property(nonatomic, weak) KodiWebView* owner;
@end

@implementation KodiWebWindow

- (BOOL)canBecomeKeyWindow
{
  return YES;
}

- (void)becomeKeyWindow
{
  [super becomeKeyWindow];
  // Kodi stops processing input when its own window resigns key. Keep it going.
  if (auto* winSystem = dynamic_cast<CWinSystemOSX*>(CServiceBroker::GetWinSystem()))
    winSystem->enableInputEvents();
}

// AppKit offers function keys such as the arrows to the views as key equivalents first, and
// the web view takes them. All keys shall go through sendEvent, where the owner of the view
// decides who gets them.
- (BOOL)performKeyEquivalent:(NSEvent*)event
{
  return NO;
}

- (void)sendEvent:(NSEvent*)event
{
  if (event.type != NSEventTypeKeyDown && event.type != NSEventTypeKeyUp)
  {
    // Pointer input of this window never reaches Kodi, which counts input as activity.
    if (NSEventMaskFromType(event.type) & POINTER_EVENTS)
      [self.owner pointerInput];
    [super sendEvent:event];
    return;
  }

  KodiWebView* owner = self.owner;
  if (!owner)
    [self.parentWindow sendEvent:event];
  else if (![owner handleKeyEvent:event])
    [owner passKeyEventToKodi:event];
}

@end

@implementation KodiWebView
{
  std::weak_ptr<CWebBackendOSXState> _state;
  std::vector<std::pair<std::string, std::string>> _loadHeaders;
  std::string _pageRequestPrompt;
  bool _asksForDocuments;
  CGFloat _viewportWidth;
  CGFloat _viewportHeight;
  WebRequestId _lastRequest;
  NSMutableDictionary<NSNumber*, void (^)(NSString*)>* _pageRequests;
  NSMutableDictionary<NSNumber*, KodiWebDocumentRequest*>* _documentRequests;
  NSMutableDictionary<NSNumber*, id<WKURLSchemeTask>>* _resourceRequests;
  NSEvent* _keptKey; // key down kept until its release or until the key counts as held
  NSTimeInterval _forwardedKeyDown; // timestamp of the last key down given to the web view
  CWebMediaReports _media;
}

- (instancetype)initWithState:(const std::shared_ptr<CWebBackendOSXState>&)state
                         view:(WebViewId)view
                        setup:(const WebViewSetup&)setup
                       parent:(NSWindow*)parent
{
  self = [super init];
  if (!self)
    return nil;

  _state = state;
  _viewId = view;
  _parent = parent;
  _loadHeaders = setup.loadHeaders;
  _pageRequestPrompt = setup.pageRequestPrompt;
  _asksForDocuments = setup.documentRequests;
  _viewportWidth = setup.viewportWidth;
  _viewportHeight = setup.viewportHeight;
  _lastRequest = 0;
  _pageRequests = [NSMutableDictionary new];
  _documentRequests = [NSMutableDictionary new];
  _resourceRequests = [NSMutableDictionary new];

  KodiWebViewHandler* handler = [KodiWebViewHandler new];
  handler.owner = self;

  WKWebViewConfiguration* config = [WKWebViewConfiguration new];
  config.processPool = ProcessPool();
  config.websiteDataStore = DataStoreFor(setup.storageProfile);
  config.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
  // Pages served over http load over http. Upgraded hosts may answer https with a certificate
  // for another name, and the navigation fails.
  if (@available(macOS 11.3, *))
    config.upgradeKnownHostsToHTTPS = NO;
  for (const std::string& scheme : setup.ownedSchemes)
    [config setURLSchemeHandler:handler forURLScheme:ToNSString(scheme)];

  WKUserContentController* content = [WKUserContentController new];
  if (@available(macOS 11.0, *))
  {
    WKContentWorld* world = [WKContentWorld worldWithName:@(MEDIA_REPORT_WORLD)];
    [content addScriptMessageHandler:handler contentWorld:world name:@(MEDIA_REPORT_HANDLER)];
    WKUserScript* script =
        [[WKUserScript alloc] initWithSource:ToNSString(MediaReportScript())
                               injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                            forMainFrameOnly:NO
                              inContentWorld:world];
    [content addUserScript:script];
  }
  else
  {
    [content addScriptMessageHandler:handler name:@(MEDIA_REPORT_HANDLER)];
    [content addUserScript:DocumentStartScript(ToNSString(MediaReportScript()), true)];
  }
  for (const WebScript& script : setup.documentStartScripts)
    [content addUserScript:DocumentStartScript(ToNSString(script.source), script.allFrames)];
  config.userContentController = content;

  NSRect contentRect = [parent contentRectForFrameRect:parent.frame];

  _webView = [[WKWebView alloc]
      initWithFrame:NSMakeRect(0, 0, contentRect.size.width, contentRect.size.height)
      configuration:config];
  if (!setup.userAgent.empty())
    _webView.customUserAgent = ToNSString(setup.userAgent);
  _webView.UIDelegate = self;
  _webView.navigationDelegate = self;
  for (NSString* keyPath : NAVIGATION_KEY_PATHS)
    [_webView addObserver:self forKeyPath:keyPath options:0 context:&g_navigationContext];
  if (setup.transparent)
    [_webView setValue:@NO forKey:@"drawsBackground"];

  NSView* container = [[NSView alloc] initWithFrame:_webView.frame];
  [container addSubview:_webView];

  // Kodi renders its GUI into this view's layer, shown above the page.
  _topLayerView = [[NSView alloc] initWithFrame:container.bounds];
  _topLayerView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  _topLayerView.wantsLayer = YES;
  [container addSubview:_topLayerView];

  KodiWebWindow* window = [[KodiWebWindow alloc] initWithContentRect:contentRect
                                                           styleMask:NSWindowStyleMaskBorderless
                                                             backing:NSBackingStoreBuffered
                                                               defer:NO];
  window.owner = self;
  window.opaque = NO;
  window.backgroundColor = NSColor.clearColor;
  window.hasShadow = NO;
  window.ignoresMouseEvents = YES;
  window.releasedWhenClosed = NO;
  window.contentView = container;
  _window = window;
  [parent addChildWindow:_window ordered:NSWindowAbove];
  [_window makeKeyWindow];
  [_window makeFirstResponder:_webView];

  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(parentDidResize:)
                                             name:NSWindowDidResizeNotification
                                           object:parent];
  [self updateGeometry];
  return self;
}

- (void)dealloc
{
  [NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)notify:(std::function<void(IWebBackendObserver&)>)call
{
  if (const auto state = _state.lock())
    state->Notify(std::move(call));
}

- (void)parentDidResize:(NSNotification*)notification
{
  [self updateGeometry];
}

- (void)updateGeometry
{
  // The window keeps its titled style mask in native full screen, so derive the drawable
  // area from the content view itself rather than from the frame.
  NSView* contentView = self.parent.contentView;
  NSRect contentRect = [self.parent convertRectToScreen:[contentView convertRect:contentView.bounds
                                                                          toView:nil]];
  const NSSize contentSize = [contentView convertRectToBacking:contentView.bounds].size;

  // The viewport is the largest area of its aspect ratio centred in the window, like a full
  // screen video.
  NSRect viewRect = NSMakeRect(0, 0, contentRect.size.width, contentRect.size.height);
  CGFloat zoom = 1;
  if (_viewportWidth > 0 && _viewportHeight > 0)
  {
    zoom = std::min(contentRect.size.width / _viewportWidth,
                    contentRect.size.height / _viewportHeight);
    viewRect.size = NSMakeSize(_viewportWidth * zoom, _viewportHeight * zoom);
    viewRect.origin = NSMakePoint((contentRect.size.width - viewRect.size.width) / 2,
                                  (contentRect.size.height - viewRect.size.height) / 2);
  }
  [self.window setFrame:contentRect display:YES];
  self.webView.frame = viewRect;
  if (@available(macOS 11.0, *))
    self.webView.pageZoom = zoom;

  if (const auto state = _state.lock())
    state->SetViewSize(_viewId, static_cast<float>(contentSize.width),
                       static_cast<float>(contentSize.height));
}

- (void)close
{
  for (NSNumber* request in _pageRequests)
    _pageRequests[request](nil);
  [_pageRequests removeAllObjects];
  for (NSNumber* request in _documentRequests)
    _documentRequests[request].decide(WKNavigationResponsePolicyCancel);
  [_documentRequests removeAllObjects];
  NSError* cancelled = [NSError errorWithDomain:NSURLErrorDomain
                                           code:NSURLErrorCancelled
                                       userInfo:nil];
  for (NSNumber* request in _resourceRequests)
    [_resourceRequests[request] didFailWithError:cancelled];
  [_resourceRequests removeAllObjects];
  _keptKey = nil;

  [self.parent removeChildWindow:self.window];
  [self.window orderOut:nil];
  [self.parent makeKeyWindow];
  [self.webView stopLoading];
  WKUserContentController* content = self.webView.configuration.userContentController;
  if (@available(macOS 11.0, *))
  {
    WKContentWorld* world = [WKContentWorld worldWithName:@(MEDIA_REPORT_WORLD)];
    [content removeScriptMessageHandlerForName:@(MEDIA_REPORT_HANDLER) contentWorld:world];
  }
  else
    [content removeScriptMessageHandlerForName:@(MEDIA_REPORT_HANDLER)];
  self.webView.UIDelegate = nil;
  self.webView.navigationDelegate = nil;
  for (NSString* keyPath : NAVIGATION_KEY_PATHS)
    [self.webView removeObserver:self forKeyPath:keyPath context:&g_navigationContext];
}

- (void)loadUrl:(NSString*)url
{
  NSURL* nsUrl = [NSURL URLWithString:url];
  if (!nsUrl)
  {
    CLog::Log(LOGERROR, "CWebBackendOSX: view {} cannot load a URL of {} characters", _viewId,
              url.length);
    return;
  }
  CLog::Log(LOGINFO, "CWebBackendOSX: view {} loading", _viewId);
  NSMutableURLRequest* request = [NSMutableURLRequest requestWithURL:nsUrl];
  for (const auto& [name, value] : _loadHeaders)
    [request setValue:ToNSString(value) forHTTPHeaderField:ToNSString(name)];
  [self.webView loadRequest:request];
}

- (void)navigate:(WebNavigation)navigation
{
  switch (navigation)
  {
    case WebNavigation::BACK:
      [self.webView goBack];
      break;
    case WebNavigation::FORWARD:
      [self.webView goForward];
      break;
    case WebNavigation::RELOAD:
      [self.webView reload];
      break;
  }
}

- (void)runScript:(NSString*)script
{
  [self.webView evaluateJavaScript:script completionHandler:nil];
}

- (void)setVisible:(BOOL)visible
{
  self.webView.hidden = !visible;
  if (visible)
  {
    // Regain the key status given up while hidden, otherwise the page stays inactive and
    // WebKit no longer renders :focus.
    [self.window makeKeyWindow];
    [self.window makeFirstResponder:self.webView];
  }
  else
  {
    [self.parent makeKeyWindow];
  }
}

#pragma mark - Keys

- (void)forwardKeyEvent:(NSEvent*)event
{
  // A real event is trusted by the page, so Enter activates the focused element and
  // consent dialogs accept the input.
  if (event.type == NSEventTypeKeyDown)
  {
    _forwardedKeyDown = event.timestamp;
    [self.webView keyDown:event];
  }
  else
  {
    [self.webView keyUp:event];
  }
}

- (void)sendKey:(MacKey)key down:(BOOL)down
{
  NSString* characters = [NSString stringWithCharacters:&key.character length:1];
  NSEvent* event = [NSEvent keyEventWithType:down ? NSEventTypeKeyDown : NSEventTypeKeyUp
                                    location:NSZeroPoint
                               modifierFlags:0
                                   timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:self.window.windowNumber
                                     context:nil
                                  characters:characters
                 charactersIgnoringModifiers:characters
                                   isARepeat:NO
                                     keyCode:key.keyCode];
  [self forwardKeyEvent:event];
}

- (void)passKeyEventToKodi:(NSEvent*)event
{
  g_passingToKodi = true;
  [self.parent sendEvent:event];
  g_passingToKodi = false;
}

- (void)keepKeyEvent:(NSEvent*)event
{
  _keptKey = event;
  __weak KodiWebView* weakSelf = self;
  dispatch_after(
      dispatch_time(DISPATCH_TIME_NOW, KODI::KEYBOARD::KEY_HOLD_TRESHOLD * NSEC_PER_MSEC),
      dispatch_get_main_queue(), ^{
        [weakSelf keyHeld:event];
      });
}

- (void)keyHeld:(NSEvent*)event
{
  if (_keptKey != event)
    return;
  _keptKey = nil;
  if (const auto state = _state.lock())
    state->KeyHeld(_viewId);
}

- (BOOL)handleKeyEvent:(NSEvent*)event
{
  const auto state = _state.lock();
  if (!state || g_passingToKodi)
    return NO;

  const bool down = event.type == NSEventTypeKeyDown;

  // WebKit resends a key down the page did not handle through NSApp. The page was given the key,
  // so it is consumed either way; seen again it would count as a held key.
  if (down && event.timestamp == _forwardedKeyDown)
    return YES;

  WebKey key;
  key.code = event.keyCode;
  key.keysym = KeysymFor(event);
  key.combination =
      (event.modifierFlags & (NSEventModifierFlagControl | NSEventModifierFlagOption |
                              NSEventModifierFlagCommand | NSEventModifierFlagShift)) != 0;
  key.text = CWebKeyRouter::TypesText(key.keysym);

  const WebKeyTarget target = state->Key(_viewId, key, down, down && event.isARepeat);

  NSEvent* kept = nil;
  if (!down && _keptKey && _keptKey.keyCode == event.keyCode)
  {
    kept = _keptKey;
    _keptKey = nil;
  }

  switch (target)
  {
    case WebKeyTarget::HOLD:
      [self keepKeyEvent:event];
      return YES;
    case WebKeyTarget::NONE:
      return YES;
    case WebKeyTarget::PAGE:
      if (kept)
        [self forwardKeyEvent:kept];
      [self forwardKeyEvent:event];
      return YES;
    case WebKeyTarget::KODI:
      if (kept)
        [self passKeyEventToKodi:kept];
      return NO;
  }
  return NO;
}

- (void)pointerInput
{
  [self notify:[view = _viewId](IWebBackendObserver& observer) { observer.OnViewInput(view); }];
}

#pragma mark - Requests

- (void)mediaReport:(NSString*)report
{
  if (!_media.Take(ToString(report)))
    return;
  [self notify:[view = _viewId, state = _media.State()](IWebBackendObserver& observer)
        { observer.OnViewMediaState(view, state); }];
}

- (void)startResourceRequest:(id<WKURLSchemeTask>)task
{
  const WebRequestId request = ++_lastRequest;
  _resourceRequests[@(request)] = task;
  [self notify:[view = _viewId, request,
                url = ToString(task.request.URL.absoluteString)](IWebBackendObserver& observer)
        { observer.OnViewResourceRequest(view, request, url); }];
}

- (void)stopResourceRequest:(id<WKURLSchemeTask>)task
{
  [_resourceRequests removeObjectsForKeys:[_resourceRequests allKeysForObject:task]];
}

- (void)answerPageRequest:(WebRequestId)request answer:(NSString*)answer
{
  void (^completionHandler)(NSString*) = _pageRequests[@(request)];
  if (!completionHandler)
    return;
  [_pageRequests removeObjectForKey:@(request)];
  completionHandler(answer);
}

- (void)answerDocumentRequest:(WebRequestId)request
                     document:(const std::optional<WebDocument>&)document
{
  KodiWebDocumentRequest* pending = _documentRequests[@(request)];
  if (!pending)
    return;
  [_documentRequests removeObjectForKey:@(request)];

  if (!document)
  {
    pending.decide(WKNavigationResponsePolicyAllow);
    return;
  }
  pending.decide(WKNavigationResponsePolicyCancel);

  NSURL* url = [NSURL URLWithString:ToNSString(document->url)] ?: pending.url;
  NSMutableArray<NSHTTPCookie*>* received = [NSMutableArray array];
  for (const std::string& value : document->setCookies)
    [received
        addObjectsFromArray:[NSHTTPCookie
                                cookiesWithResponseHeaderFields:@{@"Set-Cookie" : ToNSString(value)}
                                                         forURL:url]];
  NSData* body = [NSData dataWithBytes:document->body.data() length:document->body.size()];
  NSString* mimeType = ToNSString(document->mimeType);
  NSString* charset = ToNSString(document->charset);

  WKHTTPCookieStore* cookieStore = self.webView.configuration.websiteDataStore.httpCookieStore;
  dispatch_group_t stored = dispatch_group_create();
  for (NSHTTPCookie* cookie in received)
  {
    dispatch_group_enter(stored);
    [cookieStore setCookie:cookie
         completionHandler:^{
           dispatch_group_leave(stored);
         }];
  }
  __weak KodiWebView* weakSelf = self;
  dispatch_group_notify(stored, dispatch_get_main_queue(), ^{
    [weakSelf.webView loadData:body MIMEType:mimeType characterEncodingName:charset baseURL:url];
  });
}

- (void)answerResourceRequest:(WebRequestId)request
                     resource:(const std::optional<KODI::WEB::WebResource>&)resource
{
  id<WKURLSchemeTask> task = _resourceRequests[@(request)];
  if (!task)
    return;
  [_resourceRequests removeObjectForKey:@(request)];

  if (!resource)
  {
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain
                                               code:NSURLErrorFileDoesNotExist
                                           userInfo:nil]];
    return;
  }

  NSString* contentType = ToNSString(resource->mimeType);
  if (!resource->charset.empty())
    contentType =
        [contentType stringByAppendingFormat:@"; charset=%@", ToNSString(resource->charset)];
  NSMutableDictionary<NSString*, NSString*>* headers = [NSMutableDictionary new];
  headers[@"Content-Type"] = contentType;
  if (resource->noStore)
    headers[@"Cache-Control"] = @"no-store";
  NSHTTPURLResponse* response = [[NSHTTPURLResponse alloc] initWithURL:task.request.URL
                                                            statusCode:200
                                                           HTTPVersion:@"HTTP/1.1"
                                                          headerFields:headers];
  [task didReceiveResponse:response];
  [task didReceiveData:[NSData dataWithBytes:resource->body.data() length:resource->body.size()]];
  [task didFinish];
}

#pragma mark - Key-value observing

- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id>*)change
                       context:(void*)context
{
  if (context != &g_navigationContext)
  {
    [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
    return;
  }

  WKWebView* webView = self.webView;
  if ([keyPath isEqualToString:@"URL"])
    [self notify:[view = _viewId, url = ToString(webView.URL.absoluteString)](
                     IWebBackendObserver& observer) { observer.OnViewUrl(view, url); }];
  else if ([keyPath isEqualToString:@"title"])
    [self notify:[view = _viewId, title = ToString(webView.title)](IWebBackendObserver& observer)
          { observer.OnViewTitle(view, title); }];
  else
    [self notify:[view = _viewId, back = static_cast<bool>(webView.canGoBack),
                  forward = static_cast<bool>(webView.canGoForward)](IWebBackendObserver& observer)
          { observer.OnViewHistory(view, back, forward); }];
}

#pragma mark - WKUIDelegate

- (void)webView:(WKWebView*)webView
    runJavaScriptTextInputPanelWithPrompt:(NSString*)prompt
                              defaultText:(NSString*)defaultText
                         initiatedByFrame:(WKFrameInfo*)frame
                        completionHandler:(void (^)(NSString*))completionHandler
{
  if (_pageRequestPrompt.empty() || ToString(prompt) != _pageRequestPrompt)
  {
    completionHandler(nil);
    return;
  }

  const WebRequestId request = ++_lastRequest;
  _pageRequests[@(request)] = completionHandler;
  [self
      notify:[view = _viewId, request, body = ToString(defaultText)](IWebBackendObserver& observer)
      { observer.OnViewPageRequest(view, request, body); }];
}

- (void)webView:(WKWebView*)webView
    runJavaScriptAlertPanelWithMessage:(NSString*)message
                      initiatedByFrame:(WKFrameInfo*)frame
                     completionHandler:(void (^)(void))completionHandler
{
  completionHandler();
}

- (void)webViewDidClose:(WKWebView*)webView
{
  [self notify:[view = _viewId](IWebBackendObserver& observer) { observer.OnViewExit(view); }];
}

#pragma mark - WKNavigationDelegate

- (void)webView:(WKWebView*)webView
    decidePolicyForNavigationResponse:(WKNavigationResponse*)navigationResponse
                      decisionHandler:(void (^)(WKNavigationResponsePolicy))decisionHandler
{
  if (!_asksForDocuments || navigationResponse.canShowMIMEType || !navigationResponse.forMainFrame)
  {
    decisionHandler(WKNavigationResponsePolicyAllow);
    return;
  }

  NSURLResponse* response = navigationResponse.response;
  const WebRequestId request = ++_lastRequest;
  KodiWebDocumentRequest* pending = [KodiWebDocumentRequest new];
  pending.url = response.URL;
  pending.decide = decisionHandler;
  _documentRequests[@(request)] = pending;

  WebDocumentRequest document;
  document.url = ToString(response.URL.absoluteString);
  document.mimeType = ToString(response.MIMEType);
  CLog::Log(LOGDEBUG, "CWebBackendOSX: view {} asks for a document", _viewId);

  __weak KodiWebView* weakSelf = self;
  NSURL* url = response.URL;
  [webView.configuration.websiteDataStore.httpCookieStore
      getAllCookies:^(NSArray<NSHTTPCookie*>* cookies) {
        KodiWebView* strongSelf = weakSelf;
        if (!strongSelf)
          return;
        WebDocumentRequest withCookies = document;
        withCookies.cookies = CookieHeader(cookies, url);
        [strongSelf
            notify:[view = strongSelf.viewId, request, withCookies](IWebBackendObserver& observer)
            { observer.OnViewDocumentRequest(view, request, withCookies); }];
      }];
}

- (void)webView:(WKWebView*)webView
    didFailProvisionalNavigation:(WKNavigation*)navigation
                       withError:(NSError*)error
{
  // A superseded navigation reports NSURLErrorCancelled. Cancelling the response for a supplied
  // document reports WebKitErrorFrameLoadInterruptedByPolicyChange (102), whose constant is
  // deprecated.
  const bool cancelled = error.code == NSURLErrorCancelled ||
                         ([error.domain isEqualToString:@"WebKitErrorDomain"] && error.code == 102);
  if (!cancelled)
    CLog::Log(LOGERROR, "CWebBackendOSX: view {} navigation failed: {} {}", _viewId,
              ToString(error.domain), error.code);
}

- (void)webView:(WKWebView*)webView didCommitNavigation:(WKNavigation*)navigation
{
  [self notify:[view = _viewId, url = ToString(webView.URL.absoluteString)](
                   IWebBackendObserver& observer) { observer.OnViewNewDocument(view, url); }];
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation
{
  CLog::Log(LOGINFO, "CWebBackendOSX: view {} loaded its document", _viewId);
}

@end

namespace
{
KodiWebView* ViewOf(const std::shared_ptr<CWebBackendOSXState>& state, WebViewId view)
{
  for (KodiWebView* webView in state->m_views)
  {
    if (webView.viewId == view)
      return webView;
  }
  return nil;
}

void ShowTopLayerOfLastView(const std::shared_ptr<CWebBackendOSXState>& state)
{
  SetTopLayerSink(state->m_views.lastObject.topLayerView);
}

std::string SharedRuleListPrefix(const std::string& name)
{
  return "list." + name + ".";
}

// The store keeps compiled rules across runs, under an identifier of their content: rules are
// compiled once.
NSString* RuleListIdentifier(const std::string& prefix, const std::string& rules)
{
  return ToNSString(prefix +
                    KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, rules));
}

void RemoveOtherRuleLists(NSString* prefix, NSString* kept)
{
  WKContentRuleListStore* store = WKContentRuleListStore.defaultStore;
  [store getAvailableContentRuleListIdentifiers:^(NSArray<NSString*>* identifiers) {
    for (NSString* identifier in identifiers)
    {
      if ([identifier hasPrefix:prefix] && ![identifier isEqualToString:kept])
        [store removeContentRuleListForIdentifier:identifier
                                completionHandler:^(NSError* error){
                                }];
    }
  }];
}

void CompileRuleList(NSString* identifier,
                     NSString* rules,
                     void (^done)(WKContentRuleList* list, NSError* error))
{
  WKContentRuleListStore* store = WKContentRuleListStore.defaultStore;
  [store lookUpContentRuleListForIdentifier:identifier
                          completionHandler:^(WKContentRuleList* list, NSError* error) {
                            if (list)
                            {
                              done(list, nil);
                              return;
                            }
                            [store compileContentRuleListForIdentifier:identifier
                                                encodedContentRuleList:rules
                                                     completionHandler:done];
                          }];
}

// Calls back with the shared list once it is compiled; a list not handed to the backend yet is
// waited for.
void WhenRuleListCompiled(const std::shared_ptr<CWebBackendOSXState>& state,
                          const std::string& name,
                          void (^ready)(WKContentRuleList* list))
{
  const auto compiled = state->m_ruleLists.find(name);
  if (state->m_ruleListsCompiling.contains(name) || compiled == state->m_ruleLists.end())
  {
    state->m_ruleListWaiters[name].push_back(ready);
    return;
  }
  [WKContentRuleListStore.defaultStore
      lookUpContentRuleListForIdentifier:ToNSString(compiled->second)
                       completionHandler:^(WKContentRuleList* list, NSError* error) {
                         ready(list);
                       }];
}

void ResolveRuleListWaiters(const std::shared_ptr<CWebBackendOSXState>& state,
                            const std::string& name)
{
  const auto waiters = state->m_ruleListWaiters.find(name);
  if (waiters == state->m_ruleListWaiters.end())
    return;

  const std::vector<void (^)(WKContentRuleList*)> ready = std::move(waiters->second);
  state->m_ruleListWaiters.erase(waiters);
  for (const auto& call : ready)
  {
    if (state->m_ruleLists.contains(name))
      WhenRuleListCompiled(state, name, call);
    else
      call(nil);
  }
}

void RuleListCompiled(const std::shared_ptr<CWebBackendOSXState>& state,
                      const std::string& name,
                      NSString* identifier,
                      WKContentRuleList* list,
                      NSError* error)
{
  const auto compiling = state->m_ruleListsCompiling.find(name);
  if (compiling == state->m_ruleListsCompiling.end() || compiling->second != ToString(identifier))
    return;

  state->m_ruleListsCompiling.erase(compiling);
  if (list)
  {
    state->m_ruleLists[name] = ToString(identifier);
    RemoveOtherRuleLists(ToNSString(SharedRuleListPrefix(name)), identifier);
  }
  else
  {
    CLog::Log(LOGERROR, "CWebBackendOSX: content filter list {}: {}", name,
              ToString(error.localizedDescription));
  }

  const bool prepared = state->m_ruleLists.contains(name);
  state->Notify([name, prepared](IWebBackendObserver& observer)
                { observer.OnContentFilterListPrepared(name, prepared); });
  ResolveRuleListWaiters(state, name);
}

// Adds the view's own filters and the shared lists it names to its content, then calls back.
void ApplyContentFilters(const std::shared_ptr<CWebBackendOSXState>& state,
                         KodiWebView* webView,
                         const WebViewSetup& setup,
                         void (^applied)())
{
  WKUserContentController* content = webView.webView.configuration.userContentController;
  const WebViewId view = webView.viewId;
  __block size_t pending = 1;
  void (^add)(WKContentRuleList*) = ^(WKContentRuleList* list) {
    if (list)
      [content addContentRuleList:list];
    if (--pending == 0)
      applied();
  };

  for (const std::string& name : setup.contentFilterLists)
  {
    ++pending;
    const std::string list = name;
    WhenRuleListCompiled(state, list, ^(WKContentRuleList* compiled) {
      if (!compiled)
        CLog::Log(LOGERROR, "CWebBackendOSX: view {}: content filter list {} not applied", view,
                  list);
      add(compiled);
    });
  }

  for (const WebContentFilter& filter : setup.contentFilters)
  {
    ++pending;
    const std::string prefix = "app." + setup.storageProfile + "." + filter.name + ".";
    NSString* identifier = RuleListIdentifier(prefix, filter.rules);
    CompileRuleList(identifier, ToNSString(filter.rules),
                    ^(WKContentRuleList* list, NSError* error) {
                      if (list)
                        RemoveOtherRuleLists(ToNSString(prefix), identifier);
                      else
                        CLog::Log(LOGERROR, "CWebBackendOSX: view {}: content filter {}: {}", view,
                                  prefix, ToString(error.localizedDescription));
                      add(list);
                    });
  }
  add(nil);
}
} // unnamed namespace

CWebBackendOSX::CWebBackendOSX() : m_state(std::make_shared<CWebBackendOSXState>())
{
}

CWebBackendOSX::~CWebBackendOSX() = default;

bool CWebBackendOSX::HandleKeyEvent(NSEvent* event)
{
  const auto state = g_state.lock();
  if (!state)
    return false;

  KodiWebView* view = state->m_views.lastObject;
  return view && [view handleKeyEvent:event];
}

bool CWebBackendOSX::Start(IWebBackendObserver& observer)
{
  m_state->SetObserver(&observer);
  const auto state = m_state;
  dispatch_async(dispatch_get_main_queue(), ^{
    g_state = state;
  });
  return true;
}

void CWebBackendOSX::Stop()
{
  const auto state = m_state;
  RunOnMainThread(^{
    for (KodiWebView* view in state->m_views)
      [view close];
    [state->m_views removeAllObjects];
    SetTopLayerSink(nil);
    state->m_warmupView = nil;
    if (g_state.lock() == state)
      g_state.reset();
  });
  m_state->SetObserver(nullptr);
}

bool CWebBackendOSX::HasCapability(WebCapability capability) const
{
  switch (capability)
  {
    case WebCapability::PLATFORM_KEY_SYSTEMS:
      return true;
    case WebCapability::STORAGE_PROFILES:
      if (@available(macOS 14.0, *))
        return true;
      return false;
    case WebCapability::INPUT_FROM_KODI:
    case WebCapability::CDM_FROM_KODI:
    case WebCapability::VIDEO_LAYER:
    case WebCapability::SOFTWARE_DECODING_CHOICE:
    case WebCapability::UPLINK:
    case WebCapability::TEXT_ENTRY_IN_ANY_FRAME:
      return false;
    case WebCapability::AUDIO_THROUGH_KODI:
      // WKWebView plays pages' audio through the system mixer
      return false;
  }
  return false;
}

KODI::WINDOWING::PageSource CWebBackendOSX::GetPageSource() const
{
  return {KODI::WINDOWING::NativeViewKind::NSVIEW, {}};
}

std::string CWebBackendOSX::GetEngineProduct() const
{
  return ENGINE_PRODUCT;
}

void CWebBackendOSX::PrepareEngine(CEvent* cancel)
{
  // Never waited for: the engine starts on the main thread, which may itself wait for the caller.
  const auto state = m_state;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (state->m_warmupView)
      return;
    CLog::Log(LOGDEBUG, "CWebBackendOSX: starting the web content process");
    WKWebViewConfiguration* config = [WKWebViewConfiguration new];
    config.processPool = ProcessPool();
    state->m_warmupView = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:config];
    [state->m_warmupView loadHTMLString:@"" baseURL:nil];
  });
}

void CWebBackendOSX::OpenView(WebViewId view, const WebViewSetup& setup)
{
  const auto state = m_state;
  const WebViewSetup viewSetup = setup;
  // Deferred: creating the view takes a while and must not stall the caller.
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!viewSetup.uplink.empty())
    {
      state->Notify(
          [view](IWebBackendObserver& observer)
          { observer.OnViewUnavailable(view, "WKWebView cannot bind connections to an uplink"); });
      return;
    }
    NSWindow* parent = NSApp.mainWindow ?: NSApp.keyWindow ?: NSApp.windows.firstObject;
    if (!parent)
    {
      state->Notify([view](IWebBackendObserver& observer)
                    { observer.OnViewUnavailable(view, "no application window"); });
      return;
    }

    KodiWebView* webView = [[KodiWebView alloc] initWithState:state
                                                         view:view
                                                        setup:viewSetup
                                                       parent:parent];
    [state->m_views addObject:webView];
    ShowTopLayerOfLastView(state);
    // the page loads only after OnViewCreated(), by then with its content filters
    __weak KodiWebView* created = webView;
    ApplyContentFilters(state, webView, viewSetup, ^{
      if ([state->m_views containsObject:created])
        state->Notify([view](IWebBackendObserver& observer) { observer.OnViewCreated(view); });
    });
  });
}

void CWebBackendOSX::CloseView(WebViewId view)
{
  const auto state = m_state;
  // Deferred: the request may come from inside a call of the view.
  dispatch_async(dispatch_get_main_queue(), ^{
    KodiWebView* webView = ViewOf(state, view);
    if (!webView)
      return;

    CLog::Log(LOGINFO, "CWebBackendOSX: closing view {}", view);
    [webView close];
    [state->m_views removeObject:webView];
    state->ForgetViewSize(view);
    ShowTopLayerOfLastView(state);
    state->Notify([view](IWebBackendObserver& observer) { observer.OnViewClosed(view); });
  });
}

void CWebBackendOSX::SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer)
{
  const bool visible = layer != nullptr;
  const auto state = m_state;
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) setVisible:visible];
  });
}

void CWebBackendOSX::SetViewPointerArea(WebViewId view, const std::optional<CRect>& area)
{
  const auto state = m_state;
  const bool page = area.has_value();
  dispatch_async(dispatch_get_main_queue(), ^{
    // Mouse events the view's window ignores go to Kodi's window below.
    ViewOf(state, view).window.ignoresMouseEvents = !page;
  });
}

bool CWebBackendOSX::GetViewSize(WebViewId view, float& width, float& height) const
{
  return m_state->GetViewSize(view, width, height);
}

void CWebBackendOSX::LoadUrl(WebViewId view, const std::string& url)
{
  const auto state = m_state;
  NSString* nsUrl = ToNSString(url);
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) loadUrl:nsUrl];
  });
}

void CWebBackendOSX::Navigate(WebViewId view, WebNavigation navigation)
{
  const auto state = m_state;
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) navigate:navigation];
  });
}

void CWebBackendOSX::RunScript(WebViewId view, const std::string& script)
{
  const auto state = m_state;
  NSString* nsScript = ToNSString(script);
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) runScript:nsScript];
  });
}

void CWebBackendOSX::SendKey(WebViewId view, WebRemoteKey key, bool down)
{
  const std::optional<MacKey> macKey = MacKeyOf(key);
  if (!macKey)
    return;

  const auto state = m_state;
  const MacKey sent = *macKey;
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) sendKey:sent down:down];
  });
}

void CWebBackendOSX::AnswerPageRequest(WebViewId view,
                                       WebRequestId request,
                                       const std::string& answer)
{
  const auto state = m_state;
  NSString* nsAnswer = ToNSString(answer);
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) answerPageRequest:request answer:nsAnswer];
  });
}

void CWebBackendOSX::AnswerDocumentRequest(WebViewId view,
                                           WebRequestId request,
                                           const std::optional<WebDocument>& document)
{
  const auto state = m_state;
  const std::optional<WebDocument> answer = document;
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) answerDocumentRequest:request document:answer];
  });
}

void CWebBackendOSX::AnswerResourceRequest(WebViewId view,
                                           WebRequestId request,
                                           const std::optional<WebResource>& resource)
{
  const auto state = m_state;
  const std::optional<WebResource> answer = resource;
  dispatch_async(dispatch_get_main_queue(), ^{
    [ViewOf(state, view) answerResourceRequest:request resource:answer];
  });
}

void CWebBackendOSX::ClearStorage(const std::string& profile)
{
  const auto state = m_state;
  const std::string name = profile;
  if (@available(macOS 14.0, *))
  {
    // Queued behind the closing of the profile's views: WebKit refuses to remove a store in use
    dispatch_async(dispatch_get_main_queue(), ^{
      [WKWebsiteDataStore
          removeDataStoreForIdentifier:DataStoreIdentifier(name)
                     completionHandler:^(NSError* error) {
                       if (error)
                         CLog::Log(LOGERROR, "CWebBackendOSX: storage profile '{}': {}", name,
                                   error.localizedDescription.UTF8String);
                       state->Notify([name](IWebBackendObserver& observer)
                                     { observer.OnStorageCleared(name); });
                     }];
    });
    return;
  }
  // Without stores of their own, the profiles share the default one: nothing is the profile's.
  state->Notify([name](IWebBackendObserver& observer) { observer.OnStorageCleared(name); });
}

void CWebBackendOSX::SetContentFilterList(const std::string& name, const std::string& file)
{
  const auto state = m_state;
  const std::string list = name;
  NSString* path = ToNSString(file);
  dispatch_async(dispatch_get_main_queue(), ^{
    if (path.length == 0)
    {
      state->m_ruleLists.erase(list);
      state->m_ruleListsCompiling.erase(list);
      RemoveOtherRuleLists(ToNSString(SharedRuleListPrefix(list)), nil);
      ResolveRuleListWaiters(state, list);
      return;
    }

    NSError* error = nil;
    NSString* rules = [NSString stringWithContentsOfFile:path
                                                encoding:NSUTF8StringEncoding
                                                   error:&error];
    if (!rules)
    {
      state->m_ruleListsCompiling[list] = std::string();
      RuleListCompiled(state, list, nil, nil, error);
      return;
    }

    NSString* identifier = RuleListIdentifier(SharedRuleListPrefix(list), ToString(rules));
    state->m_ruleListsCompiling[list] = ToString(identifier);
    CompileRuleList(identifier, rules, ^(WKContentRuleList* compiled, NSError* compileError) {
      RuleListCompiled(state, list, identifier, compiled, compileError);
    });
  });
}

std::unique_ptr<IWebBackend> KODI::WEB::CreatePlatformWebBackend()
{
  return std::make_unique<CWebBackendOSX>();
}
