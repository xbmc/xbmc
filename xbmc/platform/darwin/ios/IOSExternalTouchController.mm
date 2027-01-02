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
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/mouse/MouseStat.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"

#include <atomic>
#include <cmath>
#include <iterator>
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
enum class Gesture
{
  Tap,
  LongPress,
  TwoFingerTap,
  ThreeFingerTap,
  SwipeLeft,
  SwipeRight,
  SwipeUp,
  SwipeDown,
};

// set by the application thread when it handles a swipe, read for repeating it
std::atomic<bool> s_lastSwipeInPlayback{false};
// swipes are numbered as posted and handled, so a repeat is decided by the swipe it repeats
unsigned int s_postedSwipes = 0; // main thread
unsigned int s_receivedSwipes = 0; // application thread
std::atomic<unsigned int> s_handledSwipe{0};

// runs on the application thread
void HandleGesture(void* data)
{
  const Gesture gesture = *static_cast<const Gesture*>(data);
  const unsigned int swipe = gesture >= Gesture::SwipeLeft ? ++s_receivedSwipes : 0;

  // like key presses, gestures reset the screensaver and a gesture that wakes it up is consumed
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  appPower->ResetSystemIdleTimer();
  appPower->ResetScreenSaver();
  if (appPower->WakeUpScreenSaverAndDPMS())
    return;

  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  const int windowId = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindowOrDialog();
  // a disc menu is navigated like any other menu
  const bool video = windowId == WINDOW_FULLSCREEN_VIDEO && !appPlayer->IsInMenu();
  const bool playback = video || windowId == WINDOW_VISUALISATION;
  if (gesture >= Gesture::SwipeLeft)
  {
    s_lastSwipeInPlayback = playback;
    s_handledSwipe = swipe;
  }
  int actionId = ACTION_NONE;
  switch (gesture)
  {
    case Gesture::Tap:
      if (windowId == WINDOW_FULLSCREEN_GAME)
        actionId = ACTION_SHOW_OSD;
      else
        actionId = playback ? ACTION_PLAYER_PLAYPAUSE : ACTION_SELECT_ITEM;
      break;
    case Gesture::LongPress:
      actionId = playback ? ACTION_STOP : ACTION_CONTEXT_MENU;
      break;
    case Gesture::TwoFingerTap:
      actionId = ACTION_NAV_BACK;
      break;
    case Gesture::ThreeFingerTap:
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                                 "ActivateWindow(Home)");
      break;
    case Gesture::SwipeLeft:
      actionId = playback ? ACTION_STEP_BACK : ACTION_MOVE_LEFT;
      break;
    case Gesture::SwipeRight:
      actionId = playback ? ACTION_STEP_FORWARD : ACTION_MOVE_RIGHT;
      break;
    case Gesture::SwipeUp:
      actionId = playback ? ACTION_SHOW_OSD : ACTION_MOVE_UP;
      break;
    case Gesture::SwipeDown:
      if (video)
        CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                                   "ActivateWindow(osdsubtitlesettings)");
      else if (!playback)
        actionId = ACTION_MOVE_DOWN;
      break;
  }

  if (actionId != ACTION_NONE)
  {
    // like a key press, the action plays its navigation sound
    const CAction action(actionId);
    CServiceBroker::GetGUI()->GetAudioManager().PlayActionSound(action);
    g_application.OnAction(action);
  }
}

// the playback state is only known on the application thread, so the gesture is handled there
void PostGesture(Gesture gesture)
{
  static Gesture gestures[] = {
      Gesture::Tap,       Gesture::LongPress,  Gesture::TwoFingerTap, Gesture::ThreeFingerTap,
      Gesture::SwipeLeft, Gesture::SwipeRight, Gesture::SwipeUp,      Gesture::SwipeDown};
  static KODI::MESSAGING::ThreadMessageCallback callbacks[std::size(gestures)];
  static const bool initialized = []
  {
    for (size_t i = 0; i < std::size(gestures); ++i)
      callbacks[i] = {HandleGesture, &gestures[i]};
    return true;
  }();
  (void)initialized;

  // nothing else may turn auto-lock back on while the device serves as remote
  UIApplication.sharedApplication.idleTimerDisabled = YES;

  auto messenger = CServiceBroker::GetAppMessenger();
  if (messenger)
    messenger->PostMsg(TMSG_CALLBACK, -1, -1, &callbacks[static_cast<size_t>(gesture)]);
}
} // namespace

@implementation IOSExternalTouchController
{
  NSTimer* _repeatTimer;
  Gesture _panGesture;
  unsigned int _panSwipe;
  bool _panning;
  bool _active;
  BOOL _idleTimerWasDisabled;
  UIImpactFeedbackGenerator* _lightFeedback;
  UIImpactFeedbackGenerator* _mediumFeedback;
  UIImpactFeedbackGenerator* _heavyFeedback;
  bool _followsOrientation;
}
//--------------------------------------------------------------
- (id)init
{
  UIWindowScene* mainScene = [IOSScreenManager windowSceneForScreen:UIScreen.mainScreen];
  CGRect frame = mainScene.coordinateSpace.bounds;

  self = [super init];
  if (self)
  {
    UIImage       *xbmcLogo;
    UIImageView   *xbmcLogoView;

    _internalWindow = [[UIWindow alloc] initWithWindowScene:mainScene];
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

    _active = true;
    _idleTimerWasDisabled = [UIApplication sharedApplication].idleTimerDisabled;
    [UIApplication sharedApplication].idleTimerDisabled = YES;
    [self updateOrientationSetting];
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
  return _followsOrientation ? UIInterfaceOrientationMaskAllButUpsideDown
                             : UIInterfaceOrientationMaskLandscape;
}
//--------------------------------------------------------------
// the setting can change any time, it is applied with the next touch
- (void)updateOrientationSetting
{
  // Kodi tears down its settings while quitting
  if (g_application.IsStopping())
    return;

  const bool follows = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_INPUT_TOUCHREMOTEFOLLOWSORIENTATION);
  if (follows == _followsOrientation)
    return;
  _followsOrientation = follows;
  if (@available(iOS 16.0, *))
    [self setNeedsUpdateOfSupportedInterfaceOrientations];
  else
    [UIViewController attemptRotationToDeviceOrientation];
}
//--------------------------------------------------------------
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
  [self updateOrientationSetting];
  [super touchesBegan:touches withEvent:event];
}
//--------------------------------------------------------------
- (void)moveToWindowScene:(UIWindowScene*)scene
{
  _internalWindow.windowScene = scene;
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
  _panning = false;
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
- (void)performSwipe:(Gesture)gesture
{
  [_lightFeedback impactOccurred];
  ++s_postedSwipes;
  PostGesture(gesture);
}
//--------------------------------------------------------------
- (void)stopRepeat
{
  [_repeatTimer invalidate];
  _repeatTimer = nil;
  _panning = false;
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
  // the first swipe may not be handled yet, a swipe that only woke up the screensaver never is
  // and is not repeated
  if (s_handledSwipe != _panSwipe)
  {
    [self scheduleTimer:repeatIntervalMenuSecs selector:@selector(startRepeat:) repeats:NO];
    return;
  }

  // decided by the first swipe: in playback up and down open dialogs, repeating them would
  // move the focus inside these dialogs
  const bool playback = s_lastSwipeInPlayback;
  if (playback && (_panGesture == Gesture::SwipeUp || _panGesture == Gesture::SwipeDown))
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
  [self performSwipe:_panGesture];
}
//--------------------------------------------------------------
- (IBAction)handlePan:(UIPanGestureRecognizer*)sender
{
  switch (sender.state)
  {
    case UIGestureRecognizerStateBegan:
    case UIGestureRecognizerStateChanged:
    {
      if (_panning)
        return;

      const CGPoint t = [sender translationInView:self.view];
      const CGFloat major = MAX(fabs(t.x), fabs(t.y));
      const CGFloat minor = MIN(fabs(t.x), fabs(t.y));
      // a thumb swipe often starts on a curve, its direction is taken once one axis clearly
      // dominates or the finger travelled far enough
      if (major < swipeThreshold || (minor * 2 > major && major < 2 * swipeThreshold))
        return;

      if (fabs(t.x) > fabs(t.y))
        _panGesture = t.x > 0 ? Gesture::SwipeRight : Gesture::SwipeLeft;
      else
        _panGesture = t.y > 0 ? Gesture::SwipeDown : Gesture::SwipeUp;
      _panning = true;

      [self performSwipe:_panGesture];
      _panSwipe = s_postedSwipes;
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
  PostGesture(Gesture::Tap);
}
//--------------------------------------------------------------
- (IBAction)handleLongPress:(UILongPressGestureRecognizer*)sender
{
  if (sender.state != UIGestureRecognizerStateBegan)
    return;
  [_heavyFeedback impactOccurred];
  PostGesture(Gesture::LongPress);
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
  PostGesture(Gesture::TwoFingerTap);
}
//--------------------------------------------------------------
- (IBAction)handleThreeFingerTap:(UITapGestureRecognizer*)sender
{
  [_heavyFeedback impactOccurred];
  PostGesture(Gesture::ThreeFingerTap);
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
  // Kodi tears down its components while quitting
  if (g_application.IsStopping() || ![keyPath isEqualToString:@"outputVolume"])
    return;

  const int percent =
      static_cast<int>(std::lround([change[NSKeyValueChangeNewKey] floatValue] * 100));
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13376),
      StringUtils::Format("{} %", percent), 1500, false, 1000, "ios.systemvolume");
}
//--------------------------------------------------------------
- (void)deactivate
{
  if (!_active)
    return;
  _active = false;

  [self stopSleepTimer];
  [self stopRepeat];
  [[AVAudioSession sharedInstance] removeObserver:self forKeyPath:@"outputVolume"];
  [UIApplication sharedApplication].idleTimerDisabled = _idleTimerWasDisabled;
  _internalWindow.hidden = YES;
}
//--------------------------------------------------------------
- (void)dealloc
{
  [self deactivate];
}
//--------------------------------------------------------------
@end
