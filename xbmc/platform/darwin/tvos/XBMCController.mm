/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "platform/darwin/tvos/XBMCController.h"

#include "CompileInfo.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "application/AppEnvironment.h"
#include "application/AppParams.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/ApplicationMessenger.h"
#include "network/Network.h"
#include "network/NetworkServices.h"
#include "platform/xbmc.h"
#include "powermanagement/PowerManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#import "windowing/tvos/WinEventsTVOS.h"
#import "windowing/tvos/WinSystemTVOS.h"

#import "platform/darwin/ios-common/AnnounceReceiver.h"
#import "platform/darwin/ios-common/DarwinEmbedNowPlayingInfoManager.h"
#import "platform/darwin/tvos/TVOSDisplayManager.h"
#import "platform/darwin/tvos/TVOSEAGLView.h"
#import "platform/darwin/tvos/TVOSTopShelf.h"
#import "platform/darwin/tvos/XBMCApplication.h"
#import "platform/darwin/tvos/input/LibInputHandler.h"
#import "platform/darwin/tvos/input/LibInputRemote.h"
#import "platform/darwin/tvos/input/LibInputTouch.h"
#include "platform/darwin/tvos/powermanagement/TVOSPowerSyscall.h"

#import <AVFoundation/AVSampleBufferDisplayLayer.h>
#import <AVKit/AVDisplayManager.h>
#if __TV_OS_VERSION_MAX_ALLOWED >= 170000
#import <AVFoundation/AVSampleBufferVideoRenderer.h>
#endif
#include <cmath>

#import <AVKit/UIWindow.h>
#include <unistd.h>

XBMCController* g_xbmcController;

#pragma mark - XBMCController implementation
@implementation XBMCController

@synthesize appAlive = m_appAlive;
@synthesize MPNPInfoManager;
@synthesize displayManager;
@synthesize inputHandler;
@synthesize glView;
@synthesize videoLayer;
@synthesize videoLayerContainer;
@synthesize videoLayerGeneration;

#pragma mark - UIView Keyboard

- (void)activateKeyboard:(UIView*)view
{
  [self.view addSubview:view];
  glView.userInteractionEnabled = NO;
}

- (void)deactivateKeyboard:(UIView*)view
{
  [view removeFromSuperview];
  glView.userInteractionEnabled = YES;
  [self becomeFirstResponder];
}

- (void)nativeKeyboardActive:(bool)active
{
  // Not used on tvOS
}

#pragma mark - View

- (void)viewDidLoad
{
  [super viewDidLoad];

  glView = [[TVOSEAGLView alloc] initWithFrame:self.view.bounds withScreen:[UIScreen mainScreen]];

  // Check if screen is Retina
  displayManager.screenScale = [glView getScreenScale:[UIScreen mainScreen]];

  self.view.backgroundColor = UIColor.blackColor;
  [self.view addSubview:glView];

  [inputHandler.inputTouch createSwipeGestureRecognizers];
  [inputHandler.inputTouch createPanGestureRecognizers];
  [inputHandler.inputTouch createPressGesturecognizers];
  [inputHandler.inputTouch createTapGesturecognizers];

  [displayManager addModeSwitchObserver];
}

- (void)viewWillAppear:(BOOL)animated
{
  [self resumeAnimation];
  [super viewWillAppear:animated];
}

- (void)viewDidAppear:(BOOL)animated
{
  [super viewDidAppear:animated];
  [self becomeFirstResponder];
  [[UIApplication sharedApplication]
      beginReceivingRemoteControlEvents]; // @todo MPRemoteCommandCenter
}

- (void)viewWillDisappear:(BOOL)animated
{
  [self pauseAnimation];
  [super viewWillDisappear:animated];
}

- (void)viewDidUnload
{
  [[UIApplication sharedApplication] endReceivingRemoteControlEvents];
  [self resignFirstResponder];
  [super viewDidUnload];
}

- (UIView*)inputView
{
  // override our input view to an empty view
  // this prevents the on screen keyboard
  // which would be shown whenever this UIResponder
  // becomes the first responder (which is always the case!)
  // caused by implementing the UIKeyInput protocol
  return [[UIView alloc] initWithFrame:CGRectZero];
}

#pragma mark - FirstResponder

- (BOOL)canBecomeFirstResponder
{
  return YES;
}

#pragma mark - FrameBuffer

- (void)setFramebuffer
{
  if (!m_pause)
    [glView setFramebuffer];
}

- (bool)presentFramebuffer
{
  if (!m_pause)
    return [glView presentFramebuffer];
  else
    return FALSE;
}

- (BOOL)enableVideoLayer
{
#if __TV_OS_VERSION_MAX_ALLOWED >= 170000
  if (@available(tvOS 17.0, *))
  {
    __block BOOL enabled = NO;
    void (^configure)(void) = ^{
      if (self.videoLayer == nil)
      {
        self.videoLayerGeneration = self.videoLayerGeneration + 1;
        self.videoLayerContainer = [CALayer layer];
        self.videoLayerContainer.frame = self.view.bounds;
        self.videoLayerContainer.masksToBounds = YES;
        self.videoLayer = [AVSampleBufferDisplayLayer layer];
        self.videoLayer.videoGravity = AVLayerVideoGravityResize;
        self.videoLayer.frame = self.videoLayerContainer.bounds;
        [self.videoLayerContainer addSublayer:self.videoLayer];
        [self.view.layer insertSublayer:self.videoLayerContainer below:self.glView.layer];
      }
      self.glView.opaque = NO;
      self.glView.layer.opaque = NO;
      enabled = self.videoLayer != nil;
    };
    if ([NSThread isMainThread])
      configure();
    else
      dispatch_sync(dispatch_get_main_queue(), configure);
    return enabled;
  }
#endif
  return NO;
}

- (void)disableVideoLayer
{
  void (^disable)(void) = ^{
#if __TV_OS_VERSION_MAX_ALLOWED >= 170000
    if (@available(tvOS 17.0, *))
      [self.videoLayer.sampleBufferRenderer flush];
#endif
    self.videoLayerGeneration = self.videoLayerGeneration + 1;
    [self.videoLayer removeFromSuperlayer];
    self.videoLayer = nil;
    [self.videoLayerContainer removeFromSuperlayer];
    self.videoLayerContainer = nil;
    self.glView.layer.opaque = YES;
    self.glView.opaque = YES;
  };
  if ([NSThread isMainThread])
    disable();
  else
    dispatch_sync(dispatch_get_main_queue(), disable);
}

- (void)setVideoLayerFrame:(CGRect)frame
                sourceRect:(CGRect)sourceRect
               orientation:(unsigned int)orientation
{
  const NSUInteger generation = self.videoLayerGeneration;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.videoLayerGeneration == generation)
    {
      [CATransaction begin];
      [CATransaction setDisableActions:YES];
      self.videoLayerContainer.frame = frame;
      self.videoLayerContainer.hidden = CGRectIsEmpty(frame) || CGRectIsEmpty(sourceRect);
      if (self.videoLayerContainer.hidden)
      {
        [CATransaction commit];
        return;
      }

      const CGAffineTransform rotation = CGAffineTransformMakeRotation(orientation * M_PI / 180.0);
      const CGRect unit = CGRectApplyAffineTransform(CGRectMake(0, 0, 1, 1), rotation);
      CGRect source = CGRectApplyAffineTransform(sourceRect, rotation);
      source.origin.x -= unit.origin.x;
      source.origin.y -= unit.origin.y;
      const CGSize fullSize =
          CGSizeMake(frame.size.width / source.size.width, frame.size.height / source.size.height);
      const CGSize size = orientation == 90 || orientation == 270
                              ? CGSizeMake(fullSize.height, fullSize.width)
                              : fullSize;
      self.videoLayer.bounds = CGRectMake(0.0, 0.0, size.width, size.height);
      self.videoLayer.position = CGPointMake((0.5 - source.origin.x) * fullSize.width,
                                             (0.5 - source.origin.y) * fullSize.height);
      [self.videoLayer setAffineTransform:rotation];
      [CATransaction commit];
    }
  });
}

- (void)enqueueVideoSampleBuffer:(CMSampleBufferRef)sampleBuffer
{
#if __TV_OS_VERSION_MAX_ALLOWED >= 170000
  if (@available(tvOS 17.0, *))
  {
    const NSUInteger generation = self.videoLayerGeneration;
    CFRetain(sampleBuffer);
    dispatch_async(dispatch_get_main_queue(), ^{
      AVSampleBufferVideoRenderer* renderer =
          self.videoLayerGeneration == generation ? self.videoLayer.sampleBufferRenderer : nil;
      if (renderer != nil)
      {
        if (renderer.status == AVQueuedSampleBufferRenderingStatusFailed)
        {
          CLog::Log(LOGWARNING, "XBMCController: video renderer failed (code {}), flushing",
                    renderer.error.code);
          [renderer flush];
        }
        if (renderer.readyForMoreMediaData)
          [renderer enqueueSampleBuffer:sampleBuffer];
      }
      CFRelease(sampleBuffer);
    });
  }
#endif
}

- (void)flushVideoLayer
{
#if __TV_OS_VERSION_MAX_ALLOWED >= 170000
  if (@available(tvOS 17.0, *))
  {
    // Frames submitted before a seek must not arrive after the flush.
    const NSUInteger generation = self.videoLayerGeneration + 1;
    self.videoLayerGeneration = generation;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self.videoLayerGeneration == generation)
        [self.videoLayer.sampleBufferRenderer flush];
    });
  }
#endif
}

- (CGRect)fullscreenSubviewFrame
{
    return UIScreen.mainScreen.bounds;
}

- (void)didReceiveMemoryWarning
{
  // Releases the view if it doesn't have a superview.
  [super didReceiveMemoryWarning];
  // Release any cached data, images, etc. that aren't in use.
}

#pragma mark - BackgroundTask

- (void)beginEnterBackgroundTask
{
  CLog::Log(LOGDEBUG, "{}", __PRETTY_FUNCTION__);
  // we have to alloc the background task for keep network working after screen lock and dark.
  if (m_enterBackgroundTaskId == UIBackgroundTaskInvalid)
    m_enterBackgroundTaskId =
        [[UIApplication sharedApplication] beginBackgroundTaskWithExpirationHandler:nil];
}

- (void)endEnterBackgroundTask
{
  CLog::Log(LOGDEBUG, "{}", __PRETTY_FUNCTION__);
  if (m_enterBackgroundTaskId != UIBackgroundTaskInvalid)
  {
    [[UIApplication sharedApplication] endBackgroundTask:m_enterBackgroundTaskId];
    m_enterBackgroundTaskId = UIBackgroundTaskInvalid;
  }
}

#pragma mark - AppFocus

- (void)enterBackground
{
  // UIKit can deliver this while Kodi is still starting up or already shutting down
  if (g_application.m_bStop)
    return;

  if (!g_application.IsInitialized())
  {
    // Apply the background state once startup has finished, unless a later
    // foreground or background event has superseded this one
    const NSUInteger transition = ++m_appFocusTransition;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(),
                   ^{
                     if (self->m_pause && transition == self->m_appFocusTransition)
                       [self enterBackground];
                   });
    return;
  }

  CLog::Log(LOGDEBUG, "{}", __PRETTY_FUNCTION__);
  [self beginEnterBackgroundTask];

  // We need this hack, without it we stay stuck forever in
  //    CPowerManager::OnSleep()
  //    CApplication::StopPlaying()
  //    CGUIWindowManager::ProcessRenderLoop
  //TODO: Understand why we need this hack and fix the bug to remove this hack
  if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_SLIDESHOW ||
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO ||
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_GAME ||
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_VISUALISATION)
    CServiceBroker::GetGUI()->GetWindowManager().PreviousWindow();

  dynamic_cast<CTVOSPowerSyscall*>(CServiceBroker::GetPowerManager().GetPowerSyscall())
      ->SetOnPause();
  CServiceBroker::GetPowerManager().ProcessEvents();

  CWinSystemTVOS* winSystem = dynamic_cast<CWinSystemTVOS*>(CServiceBroker::GetWinSystem());
  winSystem->OnAppFocusChange(false);

  CServiceBroker::GetNetwork().GetServices().Stop(true);

  [self endEnterBackgroundTask];
}

- (void)enterForeground
{
  ++m_appFocusTransition;

  // UIKit can deliver this while Kodi is still starting up or already shutting down
  if (!g_application.IsInitialized() || g_application.m_bStop)
    return;

  CLog::Log(LOGDEBUG, "{}", __PRETTY_FUNCTION__);

  // If enterBackground task is still running, wait
  while (m_enterBackgroundTaskId != UIBackgroundTaskInvalid)
  {
    CLog::Log(LOGDEBUG, "{}: enterBackground task still running, wait", __PRETTY_FUNCTION__);
    usleep(50 * 1000);
  }

  CServiceBroker::GetNetwork().GetServices().Start();

  CWinSystemTVOS* winSystem = dynamic_cast<CWinSystemTVOS*>(CServiceBroker::GetWinSystem());
  winSystem->OnAppFocusChange(true);

  dynamic_cast<CTVOSPowerSyscall*>(CServiceBroker::GetPowerManager().GetPowerSyscall())
      ->SetOnResume();
  CServiceBroker::GetPowerManager().ProcessEvents();

  // this handles what to do if we got pushed
  // into foreground by a topshelf item select/play
  CTVOSTopShelf::GetInstance().RunTopShelf();
}

#pragma mark - ScreenSaver Idletimer

- (void)disableScreenSaver
{
  dispatch_async(dispatch_get_main_queue(), ^{
    [[UIApplication sharedApplication] setIdleTimerDisabled:YES];
  });
}

- (void)enableScreenSaver
{
  dispatch_async(dispatch_get_main_queue(), ^{
    [[UIApplication sharedApplication] setIdleTimerDisabled:NO];
  });
}

- (bool)resetSystemIdleTimer
{
  // this is silly :)
  // when system screen saver kicks off, we switch to UIApplicationStateInactive, the only way
  // to get out of the screensaver is to call ourself to open an custom URL that is registered
  // in our Info.plist. The openURL method of UIApplication must be supported but we can just
  // reply NO and we get restored to UIApplicationStateActive.
  __block bool inActive = false;
  dispatch_async(dispatch_get_main_queue(), ^{
    inActive = [UIApplication sharedApplication].applicationState == UIApplicationStateInactive;
    if (inActive)
    {
      auto wakeupString =
          [[NSArray arrayWithObjects:[NSString stringWithUTF8String:CCompileInfo::GetAppName()],
                                     @"://wakeup", nil] componentsJoinedByString:@""];
      NSURL* url = [NSURL URLWithString:wakeupString];
      [[UIApplication sharedApplication] openURL:url options:@{} completionHandler:nil];
    }
  });
  return inActive;
}

#pragma mark - runtime routines

- (void)pauseAnimation
{
  m_pause = YES;
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  appPower->SetRenderGUI(false);
}

- (void)resumeAnimation
{
  m_pause = NO;
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  appPower->SetRenderGUI(true);
}

- (void)startAnimation
{
  if (!m_animating && [glView getCurrentEAGLContext])
  {
    // kick off an animation thread
    m_animationThreadLock = [[NSConditionLock alloc] initWithCondition:FALSE];
    m_animationThread = [[NSThread alloc] initWithTarget:self
                                                selector:@selector(runAnimation:)
                                                  object:m_animationThreadLock];
    [m_animationThread start];
    m_animating = YES;
  }
}

- (void)stopAnimation
{
  if (!m_animating && [glView getCurrentEAGLContext])
  {
    m_appAlive = NO;
    m_animating = NO;
    if (!g_application.m_bStop)
    {
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);
    }

    CAnnounceReceiver::GetInstance()->DeInitialize();

    // wait for animation thread to die
    if (!m_animationThread.finished)
      [m_animationThreadLock lockWhenCondition:TRUE];
  }
}

- (void)runAnimation:(id)arg
{
  @autoreleasepool
  {
    [NSThread currentThread].name = @"XBMC_Run";

    // signal the thread is alive
    NSConditionLock* myLock = arg;
    [myLock lock];

    // Prevent child processes from becoming zombies on exit
    // if not waited upon. See also Util::Command
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_flags = SA_NOCLDWAIT;
    sa.sa_handler = SIG_IGN;
    sigaction(SIGCHLD, &sa, NULL);

    setlocale(LC_NUMERIC, "C");

    int status = 0;
    try
    {
      // set up some Kodi specific relationships
      //    XBMC::Context run_context; //! @todo
      m_appAlive = YES;
      // start up with gui enabled
      status = KODI_Run(true);
      // we exited or died.
      auto& components = CServiceBroker::GetAppComponents();
      const auto appPower = components.GetComponent<CApplicationPowerHandling>();
      appPower->SetRenderGUI(false);
    }
    catch (...)
    {
      m_appAlive = FALSE;
      CLog::Log(LOGERROR, "{}Exception caught on main loop status={}. Exiting", __PRETTY_FUNCTION__,
                status);
    }

    // signal the thread is dead
    [myLock unlockWithCondition:TRUE];

    [self enableScreenSaver];
    [self performSelectorOnMainThread:@selector(CallExit) withObject:nil waitUntilDone:NO];
  }
}

#pragma mark - KODI_Run

int KODI_Run(bool renderGUI)
{
  int status = -1;

  CAppEnvironment::SetUp(std::make_shared<CAppParams>()); //! @todo : proper params

  if (!g_application.Create())
  {
    CLog::Log(LOGERROR, "ERROR: Unable to create application. Exiting");
    return status;
  }

  //this can't be set from CAdvancedSettings::Initialize()
  //because it will overwrite the loglevel set with the --debug flag
#ifdef _DEBUG
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_logLevel = LOG_LEVEL_DEBUG;
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_logLevelHint = LOG_LEVEL_DEBUG;
#else
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_logLevel = LOG_LEVEL_NORMAL;
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_logLevelHint = LOG_LEVEL_NORMAL;
#endif
  CServiceBroker::GetLogging().SetLogLevel(
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_logLevel);

  // not a failure if returns false, just means someone
  // did the init before us.
  if (!CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->Initialized())
  {
    //CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->Initialize();
    //! @todo
  }

  CAnnounceReceiver::GetInstance()->Initialize();

  // The GL context can not be made current while the app is in the background
  while (g_xbmcController->m_pause)
    usleep(50 * 1000);

  if (renderGUI && !g_application.CreateGUI())
  {
    CLog::Log(LOGERROR, "ERROR: Unable to create GUI. Exiting");
    if (g_application.Stop(EXITCODE_QUIT))
      g_application.Cleanup();
    CAppEnvironment::TearDown();
    return status;
  }
  if (!g_application.Initialize())
  {
    CLog::Log(LOGERROR, "ERROR: Unable to Initialize. Exiting");
    if (g_application.Stop(EXITCODE_QUIT))
      g_application.Cleanup();
    CAppEnvironment::TearDown();
    return status;
  }

  try
  {
    status = g_application.Run();
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "ERROR: Exception caught on main loop. Exiting");
    status = -1;
  }

  CAppEnvironment::TearDown();

  return status;
}

- (void)CallExit
{
  exit(0);
}

- (AVDisplayManager*)avDisplayManager __attribute__((availability(tvos, introduced = 11.2)))
{
  return self.view.window.avDisplayManager;
}

#pragma mark - EAGLContext

- (EAGLContext*)getEAGLContextObj
{
  return [glView getCurrentEAGLContext];
}

#pragma mark - remoteControlReceivedWithEvent forwarder
//  remoteControlReceived requires subclassing of UIViewController
//  Just implement as a forwarding class to CLibRemote so it doesn't need to subclass
- (void)remoteControlReceivedWithEvent:(UIEvent*)receivedEvent
{
  if (receivedEvent.type == UIEventTypeRemoteControl)
  {
    [inputHandler.inputRemote remoteControlEvent:receivedEvent];
  }
}

#pragma mark - init/deinit

- (void)dealloc
{
  [displayManager removeModeSwitchObserver];
  // stop background task (if running)
  [self endEnterBackgroundTask];

  [self stopAnimation];
}

- (instancetype)init
{
  self = [super init];
  if (!self)
    return nil;

  m_pause = NO;
  m_appAlive = NO;
  m_animating = NO;

  m_isPlayingBeforeInactive = NO;
  m_enterBackgroundTaskId = UIBackgroundTaskInvalid;

  [self enableScreenSaver];

  g_xbmcController = self;
  MPNPInfoManager = [DarwinEmbedNowPlayingInfoManager new];
  displayManager = [TVOSDisplayManager new];
  inputHandler = [TVOSLibInputHandler new];

  return self;
}

@end
#undef BOOL
