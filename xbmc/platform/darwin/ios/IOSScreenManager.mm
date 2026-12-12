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
#import "XBMCController.h"
#include "application/Application.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/DisplaySettings.h"
#include "threads/Event.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#include "windowing/ios/WinSystemIOS.h"

#include <signal.h>

#import <Foundation/Foundation.h>
#include <objc/runtime.h>
#include <sys/resource.h>

using namespace std::chrono_literals;

const CGFloat timeSwitchingToExternalSecs = 6.0;
const CGFloat timeSwitchingToInternalSecs = 2.0;
const CGFloat timeFadeSecs                = 2.0;

static CEvent screenChangeEvent;

@implementation IOSScreenManager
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
// the real screen/mode change method
- (void)setScreen:(unsigned int)screenIdx withMode:(UIScreenMode*)mode
{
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
  // external displays may hand out an equivalent mode object, so compare sizes
  if ([newScreen currentMode] != mode &&
      !CGSizeEqualToSize([newScreen currentMode].size, mode.size))
  {
    NSLog(@"Error setting screen mode!");
    screenChangeEvent.Set();
    return;
  }
  _screenIdx = screenIdx;

  //inform the other layers
  _externalScreen = screenIdx != 0;

  [_glView setScreen:newScreen withFrameBufferResize:TRUE]; //will also resize the framebuffer

  [g_xbmcController
       activateScreen:newScreen
      withOrientation:UIInterfaceOrientationPortrait]; // will attach the screen to xbmc mainwindow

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

  // let Kodi render at the new resolution while the view is still faded out
  screenChangeEvent.Set();

  int w = [[newScreen currentMode] size].width;
  int h = [[newScreen currentMode] size].height;
  NSLog(@"Switched to screen %i with %i x %i", screenIdx, w, h);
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
    _lastTouchControllerOrientation = _mainScene.interfaceOrientation;
    _externalTouchController = nil;
  }

  if([self willSwitchToExternal:screenIdx])
  {
    activateExternalTouchController = true;
  }


  [UIView animateWithDuration:timeFadeSecs delay:0 options:UIViewAnimationOptionCurveEaseInOut animations:^{
    [_glView setAlpha:0.0];
  }
  completion:^(BOOL finished)
  {
    [self setScreen:screenIdx withMode:mode];
    if(activateExternalTouchController)
    {
      _externalTouchController = [[IOSExternalTouchController alloc] init];
    }
  }];
}
//--------------------------------------------------------------
- (bool) changeScreen: (unsigned int)screenIdx withMode:(UIScreenMode *)mode
{
  //screen has changed - get the new screen
  if (screenIdx >= [[IOSScreenManager screens] count])
    return false;

  //if we are about to switch to current screen
  //with current mode - don't do anything
  if (screenIdx == _screenIdx &&
      mode == (UIScreenMode*)[[[IOSScreenManager screens] objectAtIndex:screenIdx] currentMode])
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
  IOSScreenManager* mgr = [IOSScreenManager sharedInstance];
  UIScreen* mainScreen = mgr.mainScene ? mgr.mainScene.screen : [UIScreen mainScreen];
  UIWindowScene* externalScene = mgr.externalScene;
  if (externalScene != nil && externalScene.screen != nil && externalScene.screen != mainScreen)
    return @[ mainScreen, externalScene.screen ];
  return @[ mainScreen ];
}

- (UIWindowScene*)sceneForScreen:(UIScreen*)screen
{
  if (_externalScene != nil && _externalScene.screen == screen)
    return _externalScene;
  return _mainScene;
}

- (UIView*)keyboardHostView
{
  if (_externalScreen && _externalTouchController != nil)
    return _externalTouchController.view;
  return nil;
}

- (void)externalSceneConnected:(UIWindowScene*)scene
{
  _externalScene = scene;
  NSLog(@"[IOSScreenManager] External display connected (%f x %f)",
        scene.screen.currentMode.size.width, scene.screen.currentMode.size.height);
  [self syncOutputWithDisplays:0];
}

- (void)externalSceneDisconnected:(UIWindowScene*)scene
{
  if (_externalScene != scene)
    return;

  NSLog(@"[IOSScreenManager] External display disconnected");
  _externalScene = nil;
  // the window falls back to the device screen and would show the last frame rendered for the
  // external display until the screen change has been processed
  if (_screenIdx != 0)
    [_glView setAlpha:0.0];
  [self syncOutputWithDisplays:0];
}

// Moves the Kodi output to the external display if one is connected, otherwise back to the
// device screen. Never calls into Kodi synchronously from the main thread (that deadlocks with
// the application thread waiting in changeScreen), the work is posted to the application thread
// instead. If Kodi is still starting up, it is retried later.
- (void)syncOutputWithDisplays:(int)attempt
{
  bool ready = CServiceBroker::GetAppMessenger() != nullptr &&
               CServiceBroker::GetGUI() != nullptr &&
               CServiceBroker::GetGUI()->GetWindowManager().Initialized() &&
               CServiceBroker::GetWinSystem() != nullptr;
  if (!ready)
  {
    if (attempt < 120)
    {
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1 * NSEC_PER_SEC)),
                     dispatch_get_main_queue(), ^{
                       [self syncOutputWithDisplays:attempt + 1];
                     });
    }
    return;
  }

  static KODI::MESSAGING::ThreadMessageCallback syncOutput{
      [](void*)
      {
        CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
        if (winSystem == nullptr)
          return;

        const bool hasExternal = [[IOSScreenManager screens] count] > 1;
        const unsigned int screenIdx = [[IOSScreenManager sharedInstance] GetScreenIdx];
        CLog::Log(LOGINFO, "[IOSScreenManager] Sync output: external display {}, current screen {}",
                  hasExternal ? "connected" : "not connected", screenIdx);

        // switching follows the plugged display, there is nothing for the user to confirm
        CDisplaySettings::CConfirmedChange confirmed;
        if (hasExternal)
        {
          // setting may still be "External" from a previous session while we are on the
          // device screen - reset it first, otherwise SetMonitor won't trigger a change
          if (screenIdx == 0)
            CDisplaySettings::GetInstance().SetMonitor("Touchscreen");
          CDisplaySettings::GetInstance().SetMonitor("External");
        }
        else
        {
          CDisplaySettings::GetInstance().SetMonitor("Touchscreen");
        }
      },
      nullptr};

  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &syncOutput);
}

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
