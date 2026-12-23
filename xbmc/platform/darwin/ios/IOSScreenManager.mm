/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "IOSScreenManager.h"

#import "IOSEAGLView.h"
#import "IOSExternalTouchController.h"
#include "ServiceBroker.h"
#import "XBMCApplication.h"
#import "XBMCController.h"
#include "application/Application.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#include "windowing/ios/WinSystemIOS.h"

#include <atomic>
#include <signal.h>
#include <string>

#import <Foundation/Foundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <sys/resource.h>

using namespace std::chrono_literals;

const CGFloat timeSwitchingToExternalSecs = 6.0;
const CGFloat timeSwitchingToInternalSecs = 2.0;
const CGFloat timeFadeSecs                = 2.0;
const CGFloat timeReconnectSecs = 4.0;

static CEvent screenChangeEvent;
static std::atomic<bool> s_reattachExternal{false};
static unsigned int s_disconnectCount = 0;
// read by the application thread, the display may be back in a moment
static std::atomic<bool> s_waitingForReconnect{false};
// a display was plugged in while Kodi runs, it overrides a picked "Touchscreen" monitor
static std::atomic<bool> s_displayPlugged{false};

constexpr const char* CONST_TOUCHSCREEN = "Touchscreen";
constexpr const char* CONST_EXTERNAL = "External";

@implementation IOSScreenManager

+ (UIWindowScene*)windowSceneForScreen:(UIScreen*)screen
{
  for (UIScene* scene in UIApplication.sharedApplication.connectedScenes)
  {
    if (![scene isKindOfClass:UIWindowScene.class])
      continue;

    auto windowScene = static_cast<UIWindowScene*>(scene);
    if (windowScene.screen == screen)
      return windowScene;
  }
  return nil;
}
@synthesize _screenIdx;
@synthesize _externalScreen;
@synthesize _glView;
@synthesize _lastTouchControllerOrientation;

//--------------------------------------------------------------
- (void) fadeFromBlack:(CGFloat) delaySecs
{
  if([_glView alpha] != 1.0)
  {
    [UIView animateWithDuration:timeFadeSecs
                          delay:delaySecs
                        options:UIViewAnimationOptionCurveEaseInOut
                     animations:^{
                       [_glView setAlpha:1.0];
                     }
                     completion:^(BOOL finished){
                     }];
  }
}
//--------------------------------------------------------------
// the real screen/mode change method, returns false if the screen could not be changed
- (bool)setScreen:(unsigned int)screenIdx withMode:(UIScreenMode*)mode
{
  // the display may have been disconnected while fading out
  if (screenIdx >= [[IOSScreenManager screens] count])
  {
    [self fadeFromBlack:0];
    screenChangeEvent.Set();
    return false;
  }
  UIScreen* newScreen = [[IOSScreenManager screens] objectAtIndex:screenIdx];
  bool toExternal = false;

  // current screen is main screen and new screen
  // is different
  if (_screenIdx == 0 && _screenIdx != screenIdx)
    toExternal = true;

  // current screen is not main screen
  // and new screen is the same as current
  // this means we are external already but
  // for example resolution gets changed
  // treat this as toExternal for proper rotation...
  if (_screenIdx != 0 && _screenIdx == screenIdx)
    toExternal = true;

  //set new screen mode
  [newScreen setCurrentMode:mode];

  //mode couldn't be applied to external screen
  //wonkey screen!
  // external displays hand out an equivalent but different mode object
  if (!CGSizeEqualToSize([newScreen currentMode].size, mode.size))
  {
    NSLog(@"Error setting screen mode!");
    [self fadeFromBlack:0];
    screenChangeEvent.Set();
    return false;
  }
  _screenIdx = screenIdx;
  s_reattachExternal = false;

  //inform the other layers
  _externalScreen = screenIdx != 0;

  [_glView setScreen:newScreen withFrameBufferResize:TRUE]; //will also resize the framebuffer

  [g_xbmcController
       activateScreen:newScreen
      withOrientation:UIInterfaceOrientationPortrait]; // will attach the screen to xbmc mainwindow

  // the touch remote on the device screen may have turned it upright, Kodi only runs in landscape
  if (screenIdx == 0)
  {
    if (@available(iOS 16.0, *))
      [g_xbmcController setNeedsUpdateOfSupportedInterfaceOrientations];
    else
      [UIViewController attemptRotationToDeviceOrientation];
  }

  if (toExternal) //changing the external screen might need some time ...
  {
    //deactivate any overscan compensation when switching to external screens
    //tvout has a default overscan compensation and property
    //we need to switch it off here so that the tv can handle any
    //needed overscan compensation (else on tvs without "just scan" option
    //we might end up with black borders.
    [newScreen setOverscanCompensation:UIScreenOverscanCompensationNone];
    CLog::Log(LOGDEBUG, "[IOSScreenManager] Disabling overscancompensation.");

    [[IOSScreenManager sharedInstance] fadeFromBlack:timeSwitchingToExternalSecs];
  }
  else
  {
    [[IOSScreenManager sharedInstance] fadeFromBlack:timeSwitchingToInternalSecs];
  }
  [g_xbmcController setGUIInsetsFromMainThread:YES];

  // let Kodi render at the new resolution while the view is still faded out, once the
  // framebuffer has been rebuilt for it
  if (_glView.framebufferResizeRequested)
    _signalAfterResize = true;
  else
    screenChangeEvent.Set();

  int w = [[newScreen currentMode] size].width;
  int h = [[newScreen currentMode] size].height;
  NSLog(@"Switched to screen %i with %i x %i", screenIdx, w, h);
  return true;
}
//--------------------------------------------------------------
// - will fade current screen to black
// - change mode and screen
// - optionally activate external touchscreen controller when
// switching to external screen
// - fade back from black
- (void) changeScreenSelector:(NSDictionary *)dict
{
  bool activateExternalTouchController = false;
  int screenIdx = [[dict objectForKey:@"screenIdx"] intValue];
  UIScreenMode *mode = [dict objectForKey:@"screenMode"];

  if([self willSwitchToInternal:screenIdx] && _externalTouchController != nil)
  {
    _lastTouchControllerOrientation = [[UIApplication sharedApplication] statusBarOrientation];
    [_externalTouchController deactivate];
    _externalTouchController = nil;
  }

  if([self willSwitchToExternal:screenIdx])
  {
    activateExternalTouchController = true;
  }

  [UIView animateWithDuration:timeFadeSecs
      delay:0
      options:UIViewAnimationOptionCurveEaseInOut
      animations:^{
        [_glView setAlpha:0.0];
      }
      completion:^(BOOL finished) {
        if ([self setScreen:screenIdx withMode:mode] && activateExternalTouchController)
        {
          _externalTouchController = [[IOSExternalTouchController alloc] init];
        }
      }];
}
//--------------------------------------------------------------
- (bool) changeScreen: (unsigned int)screenIdx withMode:(UIScreenMode *)mode
{
  //screen has changed - get the new screen
  NSArray<UIScreen*>* screens = [IOSScreenManager screens];
  if (screenIdx >= screens.count)
    return false;

  //if we are about to switch to current screen
  //with current mode - don't do anything
  if (screenIdx == _screenIdx && !s_reattachExternal &&
      CGSizeEqualToSize(mode.size, screens[screenIdx].currentMode.size))
    return true;

  //put the params into a dict
  NSNumber *idx = [NSNumber numberWithInt:screenIdx];
  NSDictionary *dict = [NSDictionary dictionaryWithObjectsAndKeys:mode, @"screenMode",
                                                                  idx,  @"screenIdx", nil];


  CLog::Log(LOGINFO, "Changing screen to {} with {:f} x {:f}", screenIdx, [mode size].width,
            [mode size].height);
  //ensure that the screen change is done in the mainthread
  if([NSThread currentThread] != [NSThread mainThread])
  {
    [self performSelectorOnMainThread:@selector(changeScreenSelector:) withObject:dict  waitUntilDone:YES];
    screenChangeEvent.Wait(30000ms);
  }
  else
  {
    [self changeScreenSelector:dict];
  }

  // re-enumerate audio devices in that case too
  // as we might gain passthrough capabilities via HDMI
  CServiceBroker::GetActiveAE()->DeviceChange();
  return true;
}
//--------------------------------------------------------------
- (bool) willSwitchToExternal:(unsigned int) screenIdx
{
  if(_screenIdx == 0 && screenIdx != _screenIdx)
  {
    return true;
  }
  return false;
}
//--------------------------------------------------------------
- (bool) willSwitchToInternal:(unsigned int) screenIdx
{
  if(_screenIdx != 0 && screenIdx == 0)
  {
    return true;
  }
  return false;
}
//--------------------------------------------------------------
+ (NSArray<UIScreen*>*)screens
{
  UIWindowScene* externalScene = [[IOSScreenManager sharedInstance] externalScene];
  if (externalScene.screen != nil)
    return @[ UIScreen.mainScreen, externalScene.screen ];
  return @[ UIScreen.mainScreen ];
}

- (UIWindowScene*)externalScene
{
  return _externalScene;
}

- (UIView*)keyboardHostView
{
  if (_externalScreen && _externalTouchController != nil)
    return _externalTouchController.view;
  return nil;
}

- (void)deviceSceneConnected:(UIWindowScene*)scene
{
  if (@available(iOS 27.0, *))
  {
    if (_accessoryWindow != nil)
    {
      _accessoryWindow.windowScene = scene;
      return;
    }

    // Since iOS 27 an external display only gets a scene for a registered accessory, it mirrors
    // the device screen otherwise. The accessory is only available while its view controller
    // is on the device screen, but the Kodi window moves to the external display, so it is
    // registered on an empty window that stays behind. The API is looked up at runtime because
    // Kodi may be built with an older SDK.
    Class accessoryClass = NSClassFromString(@"UISceneAccessory");
    const SEL accessorySelector =
        NSSelectorFromString(@"externalNonInteractiveSceneAccessoryWithConfiguration:");
    const SEL registerSelector = NSSelectorFromString(@"registerSceneAccessory:");
    UIViewController* viewController = [[UIViewController alloc] init];
    if (![accessoryClass respondsToSelector:accessorySelector] ||
        ![viewController respondsToSelector:registerSelector])
      return;

    _accessoryWindow = [[UIWindow alloc] initWithWindowScene:scene];
    _accessoryWindow.windowLevel = UIWindowLevelNormal - 1;
    _accessoryWindow.userInteractionEnabled = NO;
    _accessoryWindow.rootViewController = viewController;
    _accessoryWindow.hidden = NO;

    UISceneConfiguration* configuration = [UISceneConfiguration
        configurationWithName:@"External Display"
                  sessionRole:UIWindowSceneSessionRoleExternalDisplayNonInteractive];
    configuration.delegateClass = XBMCExternalDisplaySceneDelegate.class;
    using MsgSend = id (*)(id, SEL, id);
    id accessory =
        reinterpret_cast<MsgSend>(objc_msgSend)(accessoryClass, accessorySelector, configuration);
    id registration =
        reinterpret_cast<MsgSend>(objc_msgSend)(viewController, registerSelector, accessory);
    [registration setValue:@YES forKey:@"enabled"];
    _accessoryRegistration = registration;
  }
}

- (void)deviceSceneReconnected:(UIWindowScene*)scene
{
  // the reconnected scene got the Kodi window, it has to go back to the external display
  if (_screenIdx != 0)
    s_reattachExternal = true;
  [_externalTouchController moveToWindowScene:scene];
  [self followExternalDisplay];
}

- (void)framebufferResized
{
  if (!_signalAfterResize)
    return;
  _signalAfterResize = false;
  screenChangeEvent.Set();
}

- (bool)isWaitingForReconnect
{
  return s_waitingForReconnect;
}

- (void)kodiStarted
{
  _kodiStarted = true;
  if (_externalScene != nil || (_screenIdx != 0 && !s_waitingForReconnect))
    [self followExternalDisplay];
}

- (void)externalSceneConnected:(UIWindowScene*)scene
{
  // a replugged display gets a new scene, the Kodi window has to be moved onto it even
  // if the output is still assigned to the external display
  if (_screenIdx != 0)
    s_reattachExternal = true;
  _externalScene = scene;
  if (_kodiStarted)
    s_displayPlugged = true;
  [self followExternalDisplay];
}

- (void)externalSceneDisconnected:(UIWindowScene*)scene
{
  if (_externalScene != scene)
    return;
  if (_screenIdx != 0)
    s_waitingForReconnect = true;
  _externalScene = nil;
  if (_screenIdx == 0)
  {
    [self followExternalDisplay];
    return;
  }

  // displays that change their mode (e.g. video glasses switching to ultrawide) reconnect
  // after a moment, the output stays on them instead of moving to the device screen meanwhile
  [self endReconnectWait:++s_disconnectCount];
}

// iOS also disconnects the display while Kodi is in the background, the wait starts again once
// Kodi is active
- (void)endReconnectWait:(unsigned int)disconnect
{
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, timeReconnectSecs * NSEC_PER_SEC),
                 dispatch_get_main_queue(), ^{
                   if (disconnect != s_disconnectCount)
                     return;
                   if (UIApplication.sharedApplication.applicationState !=
                       UIApplicationStateActive)
                   {
                     __block id observer = [NSNotificationCenter.defaultCenter
                         addObserverForName:UIApplicationDidBecomeActiveNotification
                                     object:nil
                                      queue:NSOperationQueue.mainQueue
                                 usingBlock:^(NSNotification*) {
                                   [NSNotificationCenter.defaultCenter removeObserver:observer];
                                   [self endReconnectWait:disconnect];
                                 }];
                     return;
                   }
                   s_waitingForReconnect = false;
                   if (_externalScene == nil)
                     [self followExternalDisplay];
                 });
}

// Moves the output to the external display while one is connected and back to the device
// screen otherwise. Calling into Kodi from the main thread deadlocks with changeScreen waiting
// for the main thread, so the change is posted to the application thread.
- (void)followExternalDisplay
{
  // kodiStarted catches up once Kodi is running
  if (!_kodiStarted)
    return;

  static KODI::MESSAGING::ThreadMessageCallback callback{
      [](void*)
      {
        const bool hasExternal = [[IOSScreenManager screens] count] > 1;
        const bool onExternal = [[IOSScreenManager sharedInstance] GetScreenIdx] != 0;
        const bool reattach = s_reattachExternal;
        const bool plugged = s_displayPlugged.exchange(false);
        const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
        const std::string monitor = settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR);

        // "Touchscreen" was picked by the user, only a newly plugged display overrides it
        if (hasExternal && !onExternal && !plugged && monitor == CONST_TOUCHSCREEN)
          return;

        // the output follows the plugged display, there is nothing to confirm
        CDisplaySettings::CConfirmedChange confirmed;
        auto& displaySettings = CDisplaySettings::GetInstance();

        // the display reconnected, possibly with another mode, the output stays on it
        const bool refresh = hasExternal && onExternal && reattach;
        CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
        if (refresh)
          winSystem->UpdateResolutions();

        // use the display's own mode, otherwise the mode of the previous screen is matched to
        // the closest mode of the new one, which the display may not accept. A mode picked for
        // the display is kept while it offers it, until the display or the scene of the device
        // screen reconnects, e.g. when video glasses switch to ultrawide.
        const std::string screenMode =
            settings->GetString(CSettings::SETTING_VIDEOSCREEN_SCREENMODE);
        if (refresh || hasExternal != onExternal ||
            screenMode != displaySettings.GetStringFromRes(displaySettings.GetDisplayResolution()))
          settings->SetString(CSettings::SETTING_VIDEOSCREEN_SCREENMODE, "DESKTOP");
        if (refresh)
        {
          winSystem->GetGfxContext().SetVideoResolution(RES_DESKTOP, true);
        }
        else if (hasExternal)
        {
          // the monitor setting may still be "External" while the output is on the device
          // screen, it has to change for the switch to happen
          if (!onExternal)
            displaySettings.SetMonitor(OUTPUT_NAME_DEFAULT);
          displaySettings.SetMonitor(CONST_EXTERNAL);
        }
        else if (monitor != CONST_TOUCHSCREEN)
        {
          // "Default" keeps "Touchscreen" for a choice of the user
          displaySettings.SetMonitor(OUTPUT_NAME_DEFAULT);
        }
      },
      nullptr};
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &callback);
}
//--------------------------------------------------------------
+ (id) sharedInstance
{
	static IOSScreenManager* sharedManager = nil;
	static dispatch_once_t onceToken;
	dispatch_once(&onceToken, ^{
   sharedManager = [[self alloc] init];
	});
	return sharedManager;
}
@end
