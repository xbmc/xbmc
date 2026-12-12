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
  UIWindowScene* __weak _mainScene;
  UIWindowScene* __weak _externalScene;
}
@property (readonly, getter=GetScreenIdx)unsigned int  _screenIdx;
@property (readonly, getter=isExternalScreen)bool _externalScreen;
@property(weak, setter=setView:) IOSEAGLView* _glView;
@property UIInterfaceOrientation _lastTouchControllerOrientation;
// window scene of the device's own display (UIWindowSceneSessionRoleApplication)
@property(weak) UIWindowScene* mainScene;
// window scene of a connected external display (nil if none is connected)
@property(weak, readonly) UIWindowScene* externalScene;

// list of usable screens: index 0 is the device screen, index 1 the external one (if connected).
// Replaces [UIScreen screens], which no longer reports external displays to scene based apps.
+ (NSArray<UIScreen*>*)screens;
// returns the window scene that belongs to the given screen (or the main scene)
- (UIWindowScene*)sceneForScreen:(UIScreen*)screen;
// view on the device screen that hosts the native keyboard while the output is on the
// external display (nil if the output is on the device screen)
- (UIView*)keyboardHostView;
// called by the external display scene delegate
- (void)externalSceneConnected:(UIWindowScene*)scene;
- (void)externalSceneDisconnected:(UIWindowScene*)scene;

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
// singleton access
+ (id)      sharedInstance;
@end
