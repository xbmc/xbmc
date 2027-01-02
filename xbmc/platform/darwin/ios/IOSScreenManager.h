/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

/*Class for managing the UIScreens/resolutions of an iOS device*/

#import <UIKit/UIKit.h>

@class IOSEAGLView;
@class XBMCController;
@class IOSExternalTouchController;

@interface IOSScreenManager : NSObject {

  unsigned int  _screenIdx;
  bool _externalScreen;
  IOSEAGLView* __weak _glView;
  IOSExternalTouchController *_externalTouchController;
  UIInterfaceOrientation _lastTouchControllerOrientation;
  UIWindowScene* __weak _externalScene;
  bool _signalAfterResize;
  bool _kodiStarted;
  UIWindow* _accessoryWindow;
  id _accessoryRegistration;
}
@property (readonly, getter=GetScreenIdx)unsigned int  _screenIdx;
@property (readonly, getter=isExternalScreen)bool _externalScreen;
@property(weak, setter=setView:) IOSEAGLView* _glView;
@property UIInterfaceOrientation _lastTouchControllerOrientation;

// init the screenmanager with our eaglview
//- (id)      initWithView:(IOSEAGLView *)view;
// change to screen with the given mode (might also change only the mode on the same screen)
- (bool)    changeScreen: (unsigned int)screenIdx withMode:(UIScreenMode *)mode;
// fades the screen from black back to full alpha after delaySecs seconds
- (void)    fadeFromBlack:(CGFloat) delaySecs;
// returns true if switching to screenIdx will change from internal to external screen
- (bool)    willSwitchToExternal:(unsigned int) screenIdx;
// returns true if switching to screenIdx will change from external to internal screen
- (bool)    willSwitchToInternal:(unsigned int) screenIdx;
// returns the connected window scene that is shown on the given screen
+ (UIWindowScene*)windowSceneForScreen:(UIScreen*)screen;
// the device screen at index 0, followed by the external display if one is connected.
// [UIScreen screens] does not report external displays to scene based apps.
+ (NSArray<UIScreen*>*)screens;
// view on the device screen that hosts the native keyboard while the output is on the
// external display, nil while the output is on the device screen
- (UIView*)keyboardHostView;
// called when the scene of the device screen connects
- (void)deviceSceneConnected:(UIWindowScene*)scene;
// called when UIKit reconnects the scene of the device screen
- (void)deviceSceneReconnected:(UIWindowScene*)scene;
// true while the output stays on a disconnected external display that may come back
- (bool)isWaitingForReconnect;
// called once Kodi runs, the output follows the external display from then on
- (void)kodiStarted;
// called by the view after it rebuilt its framebuffer for a new screen size
- (void)framebufferResized;
// called by the external display scene delegate
- (void)externalSceneConnected:(UIWindowScene*)scene;
- (void)externalSceneDisconnected:(UIWindowScene*)scene;
// singleton access
+ (id)      sharedInstance;
@end
