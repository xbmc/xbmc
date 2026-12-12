/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "XBMCApplication.h"

#import "IOSScreenManager.h"
#import "XBMCController.h"

#import "platform/darwin/NSLogDebugHelpers.h"

#import <AVFoundation/AVAudioSession.h>

// Kodi uses the UIScene life cycle. This is required to get a dedicated window scene for
// external displays (e.g. HDMI adapters or video glasses) instead of plain screen mirroring.

// Scene of the device's own display - hosts the Kodi main window
@interface KodiMainSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end

// Scene of an external display - Kodi moves its main window there when selected
@interface KodiExternalDisplaySceneDelegate : UIResponder <UIWindowSceneDelegate>
@end

@interface XBMCApplicationDelegate ()
- (void)createControllerForScene:(UIWindowScene*)scene;
@end

@implementation XBMCApplicationDelegate
{
  XBMCController* m_xbmcController;
}

- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:(UISceneSession*)connectingSceneSession
                                   options:(UISceneConnectionOptions*)options
{
  UISceneSessionRole role = connectingSceneSession.role;
  UISceneConfiguration* config = [[UISceneConfiguration alloc] initWithName:nil sessionRole:role];
  if ([role isEqualToString:UIWindowSceneSessionRoleApplication])
    config.delegateClass = KodiMainSceneDelegate.class;
  else
    config.delegateClass = KodiExternalDisplaySceneDelegate.class;
  return config;
}

- (void)createControllerForScene:(UIWindowScene*)scene
{
  [[IOSScreenManager sharedInstance] setMainScene:scene];

  if (m_xbmcController == nil)
  {
    m_xbmcController = [[XBMCController alloc] initWithWindowScene:scene];
    [m_xbmcController startAnimation];
  }
  else if (![[IOSScreenManager sharedInstance] isExternalScreen])
  {
    // main scene got reconnected - move the window back onto it
    [m_xbmcController activateScreen:scene.screen withOrientation:UIInterfaceOrientationPortrait];
  }
}

// - iOS6 rotation API - will be called on iOS7 runtime!--------
// - on iOS7 first application is asked for supported orientation
// - then the controller of the current view is asked for supported orientation
// - if both say OK - rotation is allowed
- (NSUInteger)application:(UIApplication *)application supportedInterfaceOrientationsForWindow:(UIWindow *)window
{
  return [[window rootViewController] supportedInterfaceOrientations];
}

- (void)applicationWillResignActive:(UIApplication *)application
{
  PRINT_SIGNATURE();

  [m_xbmcController pauseAnimation];
  [m_xbmcController becomeInactive];
}

- (void)applicationDidBecomeActive:(UIApplication *)application
{
  PRINT_SIGNATURE();

  [m_xbmcController resumeAnimation];
  [m_xbmcController enterForeground];
}

- (void)applicationDidEnterBackground:(UIApplication *)application
{
  PRINT_SIGNATURE();

  if (application.applicationState == UIApplicationStateBackground)
  {
    // the app is turn into background, not in by screen lock which has app state inactive.
    [m_xbmcController enterBackground];
  }
}

- (void)applicationWillTerminate:(UIApplication *)application
{
  PRINT_SIGNATURE();

  [m_xbmcController stopAnimation];
}

- (void)applicationWillEnterForeground:(UIApplication *)application
{
  PRINT_SIGNATURE();
}

- (BOOL)application:(UIApplication*)app
            openURL:(NSURL*)url
            options:(NSDictionary<UIApplicationOpenURLOptionsKey, id>*)options
{
  return NO;
}

- (void)applicationDidFinishLaunching:(UIApplication *)application
{
  PRINT_SIGNATURE();

  [[UIDevice currentDevice] setBatteryMonitoringEnabled:YES];
  // the Kodi controller/window is created when the main window scene connects,
  // external displays are reported via KodiExternalDisplaySceneDelegate

  NSError *err = nil;
  if (![[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:&err])
  {
    ELOG(@"AVAudioSession setCategory failed: %@", err);
  }
  err = nil;
  if (![[AVAudioSession sharedInstance] setActive: YES error: &err])
  {
    ELOG(@"AVAudioSession setActive failed: %@", err);
  }
}

- (NSArray<UIKeyCommand*>*)keyCommands
{
  @autoreleasepool
  {
    return @[
      [UIKeyCommand keyCommandWithInput:UIKeyInputUpArrow
                          modifierFlags:kNilOptions
                                 action:@selector(upPressed)],
      [UIKeyCommand keyCommandWithInput:UIKeyInputDownArrow
                          modifierFlags:kNilOptions
                                 action:@selector(downPressed)],
      [UIKeyCommand keyCommandWithInput:UIKeyInputLeftArrow
                          modifierFlags:kNilOptions
                                 action:@selector(leftPressed)],
      [UIKeyCommand keyCommandWithInput:UIKeyInputRightArrow
                          modifierFlags:kNilOptions
                                 action:@selector(rightPressed)]
    ];
  }
}

- (void)upPressed
{
  [g_xbmcController sendKey:XBMCK_UP];
}

- (void)downPressed
{
  [g_xbmcController sendKey:XBMCK_DOWN];
}

- (void)leftPressed
{
  [g_xbmcController sendKey:XBMCK_LEFT];
}

- (void)rightPressed
{
  [g_xbmcController sendKey:XBMCK_RIGHT];
}

@end

@implementation KodiMainSceneDelegate

- (XBMCApplicationDelegate*)appDelegate
{
  return (XBMCApplicationDelegate*)UIApplication.sharedApplication.delegate;
}

- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)connectionOptions
{
  if (![scene isKindOfClass:UIWindowScene.class])
    return;
  [[self appDelegate] createControllerForScene:(UIWindowScene*)scene];
}

- (void)sceneWillResignActive:(UIScene*)scene
{
  [[self appDelegate] applicationWillResignActive:UIApplication.sharedApplication];
}

- (void)sceneDidBecomeActive:(UIScene*)scene
{
  [[self appDelegate] applicationDidBecomeActive:UIApplication.sharedApplication];
}

- (void)sceneWillEnterForeground:(UIScene*)scene
{
  [[self appDelegate] applicationWillEnterForeground:UIApplication.sharedApplication];
}

- (void)sceneDidEnterBackground:(UIScene*)scene
{
  [[self appDelegate] applicationDidEnterBackground:UIApplication.sharedApplication];
}

@end

@implementation KodiExternalDisplaySceneDelegate

- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)connectionOptions
{
  if (![scene isKindOfClass:UIWindowScene.class])
    return;
  [[IOSScreenManager sharedInstance] externalSceneConnected:(UIWindowScene*)scene];
}

- (void)sceneDidDisconnect:(UIScene*)scene
{
  if (![scene isKindOfClass:UIWindowScene.class])
    return;
  [[IOSScreenManager sharedInstance] externalSceneDisconnected:(UIWindowScene*)scene];
}

@end

static void SigPipeHandler(int s)
{
  NSLog(@"We Got a Pipe Single :%d____________", s);
}

int main(int argc, char *argv[]) {
  @autoreleasepool
  {
    int retVal = 0;

    signal(SIGPIPE, SigPipeHandler);

    @try
    {
      retVal = UIApplicationMain(argc, argv, nil, NSStringFromClass(XBMCApplicationDelegate.class));
    }
    @catch (id theException)
    {
      ELOG(@"%@", theException);
    }
    @finally
    {
      ILOG(@"This always happens.");
    }

    return retVal;
  }
}
