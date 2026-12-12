/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "IOSExternalTouchController.h"

#import "IOSScreenManager.h"
#include "ServiceBroker.h"
#include "Util.h"
#import "XBMCController.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/mouse/MouseStat.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"

#include <cmath>
#include <string>

#import <AVFoundation/AVAudioSession.h>

// the screen is not looked at while an external display is in use - dim it soon
const CGFloat touchScreenDimTimeoutSecs = 5.0;
const CGFloat timeFadeSecs                    = 2.0;

// finger travel needed before a pan counts as swipe
const CGFloat swipeThreshold = 40.0;
// holding the finger after a swipe repeats it
const NSTimeInterval repeatDelaySecs = 0.45;
const NSTimeInterval repeatIntervalMenuSecs = 0.15;
const NSTimeInterval repeatIntervalPlaybackSecs = 0.6;

namespace
{
enum class SwipeDirection
{
  None,
  Left,
  Right,
  Up,
  Down
};

bool IsPlaybackView()
{
  auto gui = CServiceBroker::GetGUI();
  if (!gui)
    return false;
  const int windowId = gui->GetWindowManager().GetActiveWindowOrDialog();
  return windowId == WINDOW_FULLSCREEN_VIDEO || windowId == WINDOW_VISUALISATION;
}

void SendAction(int actionId)
{
  auto messenger = CServiceBroker::GetAppMessenger();
  if (messenger)
    messenger->PostMsg(TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                       static_cast<void*>(new CAction(actionId)));
}

void SendBuiltIn(const std::string& command)
{
  auto messenger = CServiceBroker::GetAppMessenger();
  if (messenger)
    messenger->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr, command);
}
} // namespace

@implementation IOSExternalTouchController
{
  NSTimer* _repeatTimer;
  SwipeDirection _panDirection;
  UIImpactFeedbackGenerator* _lightFeedback;
  UIImpactFeedbackGenerator* _mediumFeedback;
  UIImpactFeedbackGenerator* _heavyFeedback;
}
//--------------------------------------------------------------
- (id)init
{
  UIWindowScene* mainScene = [[IOSScreenManager sharedInstance] mainScene];
  CGRect frame = mainScene ? mainScene.coordinateSpace.bounds : [[UIScreen mainScreen] bounds];

  self = [super init];
  if (self)
  {
    UIImage       *xbmcLogo;
    UIImageView   *xbmcLogoView;

    _internalWindow = mainScene ? [[UIWindow alloc] initWithWindowScene:mainScene]
                                : [[UIWindow alloc] initWithFrame:frame];
    _touchView = [[UIView alloc] initWithFrame:frame];
    /* Turn on autoresizing for the whole hierarchy*/
    [_touchView setAutoresizesSubviews:YES];
    [_touchView setAutoresizingMask:UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight];
    [_touchView setAlpha:0.0];//start with alpha 0 and fade in with animation below
    [_touchView setMultipleTouchEnabled:YES];
    [_touchView setContentMode:UIViewContentModeCenter];

    //load the splash image
    std::string strUserSplash = CUtil::GetSplashPath();
    xbmcLogo = [UIImage imageWithContentsOfFile:[NSString stringWithUTF8String:strUserSplash.c_str()]];
    
    //make a view with the image
    xbmcLogoView = [[UIImageView alloc] initWithImage:xbmcLogo];
    //center the image and add it to the view
    [xbmcLogoView setFrame:frame];
    [xbmcLogoView setContentMode:UIViewContentModeScaleAspectFill];
    //autoresize the image frame
    [xbmcLogoView setAutoresizingMask:UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight];
    [xbmcLogoView setAutoresizesSubviews:YES];
    [_touchView addSubview:xbmcLogoView];
    //send the image to the background
    [_touchView sendSubviewToBack:xbmcLogoView];

    [[self view] addSubview: _touchView];

    [self createGestureRecognizers];

    [_internalWindow addSubview:[self view]];
    [_internalWindow setBackgroundColor:[UIColor blackColor]];
    [_internalWindow makeKeyAndVisible];
    [_internalWindow setRootViewController:self];

    [UIApplication sharedApplication].idleTimerDisabled = YES;
    // the system volume HUD only shows up on the device screen
    [[AVAudioSession sharedInstance] addObserver:self
                                      forKeyPath:@"outputVolume"
                                         options:NSKeyValueObservingOptionNew
                                         context:nil];
    [self startSleepTimer];//will fade from black too
  }
  return self;
}
//--------------------------------------------------------------
- (UIInterfaceOrientationMask)supportedInterfaceOrientations
{
  return UIInterfaceOrientationMaskLandscape;
}
//--------------------------------------------------------------
- (void)startSleepTimer
{
  NSDate *fireDate = [NSDate dateWithTimeIntervalSinceNow:touchScreenDimTimeoutSecs];

  //schedule sleep timer to fire once in touchScreenDimTimeoutSecs if not reset
  _sleepTimer       = [[NSTimer alloc] initWithFireDate:fireDate
                                      interval:1
                                      target:self
                                      selector:@selector(sleepTimerCallback:)
                                      userInfo:nil
                                      repeats:NO];
  //schedule the timer to the runloop
  NSRunLoop *runLoop = [NSRunLoop currentRunLoop];
  [self fadeFromBlack];
  [runLoop addTimer:_sleepTimer forMode:NSDefaultRunLoopMode];
}
//--------------------------------------------------------------
- (void)stopSleepTimer
{
  if(_sleepTimer != nil)
  {
    [_sleepTimer invalidate];
    _sleepTimer = nil;
  }
}
//--------------------------------------------------------------
- (void)sleepTimerCallback:(NSTimer*)theTimer
{
  [self fadeToBlack];
  [self stopSleepTimer];
}
//--------------------------------------------------------------
- (void)fadeToBlack
{
    [UIView animateWithDuration:timeFadeSecs delay:0 options:UIViewAnimationOptionCurveEaseInOut animations:^{
    [_touchView setAlpha:0.01];//fade to black (don't fade to 0.0 else we don't get gesture callbacks)
    }
    completion:^(BOOL finished){}];
}
//--------------------------------------------------------------
- (void)fadeFromBlack
{
    [UIView animateWithDuration:timeFadeSecs delay:0 options:UIViewAnimationOptionCurveEaseInOut animations:^{
    [_touchView setAlpha:1.0];//fade in to full alpha
    }
    completion:^(BOOL finished){}];
}
//--------------------------------------------------------------
- (void)createGestureRecognizers
{
  _panDirection = SwipeDirection::None;
  _lightFeedback = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
  _mediumFeedback = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleMedium];
  _heavyFeedback = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleHeavy];

  UILongPressGestureRecognizer* longPress =
      [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(handleLongPress:)];
  longPress.minimumPressDuration = 0.6;
  [self.view addGestureRecognizer:longPress];

  UITapGestureRecognizer* tap =
      [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleTap:)];
  [tap requireGestureRecognizerToFail:longPress];
  [self.view addGestureRecognizer:tap];

  UITapGestureRecognizer* twoFingerTap =
      [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleTwoFingerTap:)];
  twoFingerTap.numberOfTouchesRequired = 2;
  [self.view addGestureRecognizer:twoFingerTap];

  UITapGestureRecognizer* threeFingerTap =
      [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleThreeFingerTap:)];
  threeFingerTap.numberOfTouchesRequired = 3;
  [self.view addGestureRecognizer:threeFingerTap];

  UIPanGestureRecognizer* pan =
      [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handlePan:)];
  pan.maximumNumberOfTouches = 1;
  [self.view addGestureRecognizer:pan];
}
//--------------------------------------------------------------
- (void)performSwipe:(SwipeDirection)direction
{
  [_lightFeedback impactOccurred];

  if (IsPlaybackView())
  {
    switch (direction)
    {
      case SwipeDirection::Left:
        SendAction(ACTION_STEP_BACK);
        break;
      case SwipeDirection::Right:
        SendAction(ACTION_STEP_FORWARD);
        break;
      case SwipeDirection::Up:
        SendAction(ACTION_SHOW_OSD);
        break;
      case SwipeDirection::Down:
        SendBuiltIn("ActivateWindow(osdsubtitlesettings)");
        break;
      case SwipeDirection::None:
        break;
    }
    return;
  }

  switch (direction)
  {
    case SwipeDirection::Left:
      SendAction(ACTION_MOVE_LEFT);
      break;
    case SwipeDirection::Right:
      SendAction(ACTION_MOVE_RIGHT);
      break;
    case SwipeDirection::Up:
      SendAction(ACTION_MOVE_UP);
      break;
    case SwipeDirection::Down:
      SendAction(ACTION_MOVE_DOWN);
      break;
    case SwipeDirection::None:
      break;
  }
}
//--------------------------------------------------------------
- (void)stopRepeat
{
  [_repeatTimer invalidate];
  _repeatTimer = nil;
  _panDirection = SwipeDirection::None;
}
//--------------------------------------------------------------
- (void)scheduleTimer:(NSTimeInterval)interval selector:(SEL)selector repeats:(BOOL)repeats
{
  _repeatTimer = [NSTimer timerWithTimeInterval:interval
                                         target:self
                                       selector:selector
                                       userInfo:nil
                                        repeats:repeats];
  [[NSRunLoop mainRunLoop] addTimer:_repeatTimer forMode:NSRunLoopCommonModes];
}
//--------------------------------------------------------------
- (void)startRepeat:(NSTimer*)timer
{
  const bool playback = IsPlaybackView();
  // OSD and subtitle menu toggle - repeating them makes no sense
  if (playback && (_panDirection == SwipeDirection::Up || _panDirection == SwipeDirection::Down))
  {
    _repeatTimer = nil;
    return;
  }
  [self scheduleTimer:playback ? repeatIntervalPlaybackSecs : repeatIntervalMenuSecs
             selector:@selector(repeatSwipe:)
              repeats:YES];
}
//--------------------------------------------------------------
- (void)repeatSwipe:(NSTimer*)timer
{
  [self performSwipe:_panDirection];
}
//--------------------------------------------------------------
- (IBAction)handlePan:(UIPanGestureRecognizer*)sender
{
  switch (sender.state)
  {
    case UIGestureRecognizerStateBegan:
    case UIGestureRecognizerStateChanged:
    {
      if (_panDirection != SwipeDirection::None)
        return;

      const CGPoint t = [sender translationInView:self.view];
      if (MAX(fabs(t.x), fabs(t.y)) < swipeThreshold)
        return;

      if (fabs(t.x) > fabs(t.y))
        _panDirection = t.x > 0 ? SwipeDirection::Right : SwipeDirection::Left;
      else
        _panDirection = t.y > 0 ? SwipeDirection::Down : SwipeDirection::Up;

      [self performSwipe:_panDirection];
      [self scheduleTimer:repeatDelaySecs selector:@selector(startRepeat:) repeats:NO];
      break;
    }
    default:
      [self stopRepeat];
      break;
  }
}
//--------------------------------------------------------------
- (IBAction)handleTap:(UITapGestureRecognizer*)sender
{
  [_mediumFeedback impactOccurred];
  SendAction(IsPlaybackView() ? ACTION_PLAYER_PLAYPAUSE : ACTION_SELECT_ITEM);
}
//--------------------------------------------------------------
- (IBAction)handleLongPress:(UILongPressGestureRecognizer*)sender
{
  if (sender.state != UIGestureRecognizerStateBegan)
    return;
  [_heavyFeedback impactOccurred];
  SendAction(IsPlaybackView() ? ACTION_STOP : ACTION_CONTEXT_MENU);
}
//--------------------------------------------------------------
- (IBAction)handleTwoFingerTap:(UITapGestureRecognizer*)sender
{
  // double pulse distinguishes "back" from a normal tap
  [_lightFeedback impactOccurred];
  UIImpactFeedbackGenerator* feedback = _lightFeedback;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.12 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   [feedback impactOccurred];
                 });
  SendAction(ACTION_NAV_BACK);
}
//--------------------------------------------------------------
- (IBAction)handleThreeFingerTap:(UITapGestureRecognizer*)sender
{
  [_heavyFeedback impactOccurred];
  SendBuiltIn("ActivateWindow(Home)");
}
//--------------------------------------------------------------
- (void)viewWillAppear:(BOOL)animated
{
  [super viewWillAppear:animated];
}
//--------------------------------------------------------------
- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id>*)change
                       context:(void*)context
{
  if (![keyPath isEqualToString:@"outputVolume"])
    return;

  const int percent =
      static_cast<int>(std::lround([change[NSKeyValueChangeNewKey] floatValue] * 100));
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13376),
      StringUtils::Format("{} %", percent), 1500, false, 1000, "ios.systemvolume");
}
//--------------------------------------------------------------
- (void)dealloc
{
  [[AVAudioSession sharedInstance] removeObserver:self forKeyPath:@"outputVolume"];
  [self stopSleepTimer];
  [self stopRepeat];
  [UIApplication sharedApplication].idleTimerDisabled = NO;
}
//--------------------------------------------------------------
@end
