/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageLayerOSX.h"

#include "ServiceBroker.h"
#include "threads/CriticalSection.h"
#include "windowing/GraphicContext.h"
#include "windowing/osx/WinSystemOSX.h"

#include <algorithm>
#include <mutex>
#include <utility>

#import <AppKit/AppKit.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::OSX;

@class KodiPageLayer;

namespace KODI::WINDOWING::OSX
{
//! What the page layers of a window system share.
class CPageLayerWindows
{
public:
  explicit CPageLayerWindows(TopLayerControl topLayer) : m_topLayer(std::move(topLayer)) {}

  void SetTopLayerSink(TopLayerSink sink)
  {
    std::unique_lock lock(m_topLayerSection);
    if (m_topLayer)
      m_topLayer(std::move(sink));
  }

  void Detach()
  {
    std::unique_lock lock(m_topLayerSection);
    m_topLayer = nullptr;
  }

  // Main thread only: the layer shown last, which takes the input of Kodi's window and shows the
  // top layer, and whether an event is on its way from a layer to Kodi, which Kodi's window then
  // must not offer to the page again.
  __weak KodiPageLayer* m_shown;
  bool m_passingToKodi{false};

private:
  CCriticalSection m_topLayerSection;
  TopLayerControl m_topLayer;
};
} // namespace KODI::WINDOWING::OSX

namespace
{
constexpr NSEventMask POINTER_EVENTS =
    NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskRightMouseDown |
    NSEventMaskRightMouseUp | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp |
    NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDragged |
    NSEventMaskOtherMouseDragged | NSEventMaskScrollWheel | NSEventMaskGesture |
    NSEventMaskMagnify | NSEventMaskSwipe | NSEventMaskRotate | NSEventMaskSmartMagnify;

bool IsKeyEvent(NSEvent* event)
{
  return event.type == NSEventTypeKeyDown || event.type == NSEventTypeKeyUp;
}

bool IsPointerEvent(NSEvent* event)
{
  return (NSEventMaskFromType(event.type) & POINTER_EVENTS) != 0;
}

void RunOnMainThread(void (^block)())
{
  if (NSThread.isMainThread)
    block();
  else
    dispatch_async(dispatch_get_main_queue(), block);
}

CSize ToSize(NSSize size)
{
  return {static_cast<float>(size.width), static_cast<float>(size.height)};
}

NSSize ToNSSize(const CSize& size)
{
  return NSMakeSize(static_cast<CGFloat>(size.Width()), static_cast<CGFloat>(size.Height()));
}

NSRect ToNSRect(const CRect& rect)
{
  return NSMakeRect(static_cast<CGFloat>(rect.x1), static_cast<CGFloat>(rect.y1),
                    static_cast<CGFloat>(rect.Width()), static_cast<CGFloat>(rect.Height()));
}
} // unnamed namespace

/*!
 * The window of a page layer. It is the key window while the layer is shown, so that the page is
 * active and shows its focus.
 */
@interface KodiPageLayerWindow : NSWindow
@property(nonatomic, weak) KodiPageLayer* owner;
- (void)sendToPage:(NSEvent*)event;
@end

//! Kodi's GUI above the page, which leaves pointer input to the page beneath.
@interface KodiTopLayerView : NSView
@end

@implementation KodiTopLayerView

- (NSView*)hitTest:(NSPoint)point
{
  return nil;
}

@end

/*!
 * A page layer on the main thread: its window above Kodi's, the slot the native view is scaled in
 * onto the destination, and the top layer above the slot.
 */
@interface KodiPageLayer : NSObject
- (instancetype)initWithWindows:(const std::shared_ptr<CPageLayerWindows>&)windows
                         parent:(NSWindow*)parent;
- (void)setNativeView:(NSView*)view input:(IPageLayerInput*)input;
- (void)placeAt:(const CRect&)destination screen:(const CSize&)screen;
- (void)setVisible:(BOOL)visible;
- (void)remove;
- (BOOL)takeEvent:(NSEvent*)event;
- (BOOL)offerEvent:(NSEvent*)event;
@end

@implementation KodiPageLayerWindow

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
// the web view takes them. All keys shall go through sendEvent, where the page's input decides
// who gets them.
- (BOOL)performKeyEquivalent:(NSEvent*)event
{
  return NO;
}

- (void)sendEvent:(NSEvent*)event
{
  if (![self.owner takeEvent:event])
    [super sendEvent:event];
}

- (void)sendToPage:(NSEvent*)event
{
  [super sendEvent:event];
}

@end

@implementation KodiPageLayer
{
  std::shared_ptr<CPageLayerWindows> _windows;
  __weak NSWindow* _parent;
  KodiPageLayerWindow* _window;
  NSView* _slot;
  NSView* _topLayerView;
  NSView* _view;
  IPageLayerInput* _input;
  CRect _destination;
  CSize _screen;
  BOOL _visible;
}

- (instancetype)initWithWindows:(const std::shared_ptr<CPageLayerWindows>&)windows
                         parent:(NSWindow*)parent
{
  self = [super init];
  if (!self)
    return nil;

  _windows = windows;
  _parent = parent;
  _input = nullptr;
  return self;
}

// Kodi's drawable area: the window keeps its titled style mask in native full screen, so it comes
// from the content view itself rather than from the frame.
- (NSRect)parentContentRect
{
  NSWindow* parent = _parent;
  NSView* contentView = parent.contentView;
  return [parent convertRectToScreen:[contentView convertRect:contentView.bounds toView:nil]];
}

- (BOOL)createWindow
{
  NSWindow* parent = _parent;
  if (!parent)
    return NO;

  const NSRect contentRect = [self parentContentRect];
  NSView* container = [[NSView alloc]
      initWithFrame:NSMakeRect(0, 0, contentRect.size.width, contentRect.size.height)];
  _slot = [[NSView alloc] initWithFrame:container.bounds];
  _slot.hidden = YES;
  [container addSubview:_slot];

  // Kodi renders its GUI into this view's layer, shown above the page.
  _topLayerView = [[KodiTopLayerView alloc] initWithFrame:container.bounds];
  _topLayerView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  _topLayerView.wantsLayer = YES;
  [container addSubview:_topLayerView];

  KodiPageLayerWindow* window =
      [[KodiPageLayerWindow alloc] initWithContentRect:contentRect
                                             styleMask:NSWindowStyleMaskBorderless
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
  window.owner = self;
  window.opaque = NO;
  window.backgroundColor = NSColor.clearColor;
  window.hasShadow = NO;
  window.ignoresMouseEvents = YES;
  window.acceptsMouseMovedEvents = YES;
  window.releasedWhenClosed = NO;
  window.contentView = container;
  _window = window;

  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(parentDidResize:)
                                             name:NSWindowDidResizeNotification
                                           object:parent];
  return YES;
}

- (void)parentDidResize:(NSNotification*)notification
{
  [self layOut];
}

- (void)layOut
{
  if (!_window || !_parent)
    return;

  const NSRect contentRect = [self parentContentRect];
  [_window setFrame:contentRect display:YES];

  const CSize window = ToSize(contentRect.size);
  const CRect frame = PageFrame(_destination, _screen, window);
  if (!_view || frame.IsEmpty())
  {
    _slot.hidden = YES;
    return;
  }

  CSize writtenFor;
  const NSSize intrinsic = _view.intrinsicContentSize;
  if (intrinsic.width > 0 && intrinsic.height > 0)
    writtenFor = ToSize(intrinsic);
  const CSize layout = PageLayoutSize(writtenFor, window);

  _slot.frame = ToNSRect(frame);
  [_slot setBoundsSize:ToNSSize(layout)];
  _view.frame = ToNSRect(CRect(0, 0, layout.Width(), layout.Height()));
  _slot.hidden = NO;
}

- (void)setNativeView:(NSView*)view input:(IPageLayerInput*)input
{
  _input = input;
  if (view == _view)
    return;

  // The view may already be in the slot of the layer shown after this one.
  if (_view.superview == _slot)
    [_view removeFromSuperview];
  _view = view;
  if (!view || (!_window && ![self createWindow]))
    return;

  [_slot addSubview:view];
  [self layOut];
  if (_window.isKeyWindow)
    [_window makeFirstResponder:view];
}

- (void)placeAt:(const CRect&)destination screen:(const CSize&)screen
{
  _destination = destination;
  _screen = screen;
  [self layOut];
}

- (void)setVisible:(BOOL)visible
{
  if (visible == _visible)
    return;

  _visible = visible;
  if (visible)
    [self show];
  else
    [self hide];
}

- (void)show
{
  NSWindow* parent = _parent;
  if (!parent || (!_window && ![self createWindow]))
    return;

  [parent addChildWindow:_window ordered:NSWindowAbove];
  [self layOut];
  // Without the key status the page stays inactive and WebKit renders no :focus.
  [_window makeKeyWindow];
  if (_view)
    [_window makeFirstResponder:_view];

  _windows->m_shown = self;
  __weak NSView* topLayerView = _topLayerView;
  _windows->SetTopLayerSink(
      [topLayerView](IOSurfaceRef surface)
      {
        id contents = (__bridge id)surface;
        dispatch_async(dispatch_get_main_queue(), ^{
          topLayerView.layer.contents = contents;
        });
      });
}

- (void)hide
{
  if (!_window)
    return;

  NSWindow* parent = _parent;
  const BOOL key = _window.isKeyWindow;
  [parent removeChildWindow:_window];
  [_window orderOut:nil];
  if (key)
    [parent makeKeyWindow];

  if (_windows->m_shown == self)
  {
    _windows->m_shown = nil;
    _windows->SetTopLayerSink({});
  }
}

- (void)remove
{
  [self setVisible:NO];
  [self setNativeView:nil input:nullptr];
  [NSNotificationCenter.defaultCenter removeObserver:self];
  _window = nil;
}

- (void)passToKodi:(NSEvent*)event
{
  auto* winSystem = dynamic_cast<CWinSystemOSX*>(CServiceBroker::GetWinSystem());
  if (!winSystem)
    return;

  _windows->m_passingToKodi = true;
  winSystem->SendInputEvent(event);
  _windows->m_passingToKodi = false;
}

// An event of the layer's window: keys go to the page's input and on to Kodi where it declines
// them, pointer input goes to the page while it takes it. False for the window to dispatch it.
- (BOOL)takeEvent:(NSEvent*)event
{
  if (IsKeyEvent(event))
  {
    if (!_input || !_input->OnKey((__bridge const void*)event))
      [self passToKodi:event];
    return YES;
  }
  if (!IsPointerEvent(event) || (_input && _input->OnPointer((__bridge const void*)event)))
    return NO;

  // From the next event on, the window server hands pointer input to Kodi's window again.
  _window.ignoresMouseEvents = YES;
  [self passToKodi:event];
  return YES;
}

// An event of Kodi's window, offered to the page first.
- (BOOL)offerEvent:(NSEvent*)event
{
  if (!_input || !_window)
    return NO;
  if (IsKeyEvent(event))
    return _input->OnKey((__bridge const void*)event);
  if (!IsPointerEvent(event) || !_input->OnPointer((__bridge const void*)event))
    return NO;

  // From the next event on, the window server hands pointer input to the layer's window.
  _window.ignoresMouseEvents = NO;
  [_window sendToPage:event];
  return YES;
}

@end

namespace
{
//! A page layer of macOS; any thread, the work done on the main thread.
class CPageLayerOSX : public IPageLayer
{
public:
  explicit CPageLayerOSX(KodiPageLayer* layer) : m_layer(layer) {}

  ~CPageLayerOSX() override
  {
    KodiPageLayer* layer = m_layer;
    RunOnMainThread(^{
      [layer remove];
    });
  }

  void SetBuffer(PageBuffer buffer) override {}

  void SetNativeView(NativeViewKind kind, void* view, IPageLayerInput* input) override
  {
    KodiPageLayer* layer = m_layer;
    NSView* nativeView = kind == NativeViewKind::NSVIEW ? (__bridge NSView*)view : nil;
    RunOnMainThread(^{
      [layer setNativeView:nativeView input:nativeView ? input : nullptr];
    });
  }

  void SetDestination(const CRect& screenPixels) override
  {
    const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
    const CSize screen(static_cast<float>(std::max(info.iScreenWidth, 0)),
                       static_cast<float>(std::max(info.iScreenHeight, 0)));
    const CRect destination = screenPixels;
    KodiPageLayer* layer = m_layer;
    RunOnMainThread(^{
      [layer placeAt:destination screen:screen];
    });
  }

  void SetVisible(bool visible) override
  {
    KodiPageLayer* layer = m_layer;
    RunOnMainThread(^{
      [layer setVisible:visible];
    });
  }

  // A native view draws its pictures itself.
  void SetFrameCallback(std::function<void()> callback) override {}

  PageAllocation GetAllocation() const override { return {}; }

private:
  KodiPageLayer* m_layer;
};
} // unnamed namespace

CSize KODI::WINDOWING::OSX::PageLayoutSize(const CSize& writtenFor, const CSize& window)
{
  if (writtenFor.Width() <= 0 || writtenFor.Height() <= 0)
    return window;

  return writtenFor *
         std::min(window.Width() / writtenFor.Width(), window.Height() / writtenFor.Height());
}

CRect KODI::WINDOWING::OSX::PageFrame(const CRect& destination,
                                      const CSize& screen,
                                      const CSize& window)
{
  if (screen.Width() <= 0 || screen.Height() <= 0)
    return {};

  const float x = window.Width() / screen.Width();
  const float y = window.Height() / screen.Height();
  return {destination.x1 * x, window.Height() - destination.y2 * y, destination.x2 * x,
          window.Height() - destination.y1 * y};
}

CPageLayersOSX::CPageLayersOSX(TopLayerControl topLayer)
  : m_windows(std::make_shared<CPageLayerWindows>(std::move(topLayer)))
{
}

CPageLayersOSX::~CPageLayersOSX()
{
  Detach();
}

PageLayerCaps CPageLayersOSX::GetCaps() const
{
  PageLayerCaps caps;
  caps.nativeViews = {NativeViewKind::NSVIEW};
  caps.topLayer = TopLayerKind::OPENGL;
  return caps;
}

std::shared_ptr<IPageLayer> CPageLayersOSX::Create(const PageSource& source, NSWindow* parent)
{
  if (!parent || !GetCaps().Takes(source))
    return nullptr;

  return std::make_shared<CPageLayerOSX>([[KodiPageLayer alloc] initWithWindows:m_windows
                                                                         parent:parent]);
}

bool CPageLayersOSX::OfferEvent(NSEvent* event)
{
  if (m_windows->m_passingToKodi)
    return false;

  KodiPageLayer* shown = m_windows->m_shown;
  return shown && [shown offerEvent:event];
}

void CPageLayersOSX::Detach()
{
  m_windows->Detach();
}
