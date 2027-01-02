/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "AVPlayerController.h"

#import "FairPlayKeySession.h"
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#if defined(TARGET_DARWIN_OSX)
#import "AVPlayerView.h"
#import "windowing/osx/OpenGL/OSXGLView.h"

#import <AppKit/AppKit.h>
#elif defined(TARGET_DARWIN_TVOS)
#import "platform/darwin/tvos/TVOSEAGLView.h"
#import "platform/darwin/tvos/XBMCController.h"
#else
#import "platform/darwin/ios/IOSEAGLView.h"
#import "platform/darwin/ios/XBMCController.h"
#endif

using KODI::DARWIN::StreamDetails;

namespace
{
// Name of a codec as FFmpeg has it, which is what skins and JSON-RPC clients know.
// Protected tracks report types of their own, with a leading q or z.
std::string CodecName(FourCharCode type)
{
  switch (type)
  {
    case kCMVideoCodecType_H264:
    case 'avc3':
    case 'qavc':
    case 'zavc':
      return "h264";
    case kCMVideoCodecType_HEVC:
    case 'hev1':
    case kCMVideoCodecType_DolbyVisionHEVC:
    case 'dvhe':
    case 'qhvc':
    case 'qdh1':
      return "hevc";
    case kCMVideoCodecType_AV1:
      return "av1";
    case kAudioFormatMPEG4AAC:
    case kAudioFormatMPEG4AAC_HE:
    case kAudioFormatMPEG4AAC_HE_V2:
    case 'qaac':
    case 'zaac':
      return "aac";
    case kAudioFormatAC3:
      return "ac3";
    case kAudioFormatEnhancedAC3:
    case 'qec3':
    case 'zec3':
      return "eac3";
    default:
      break;
  }
  std::string name{static_cast<char>(type >> 24), static_cast<char>(type >> 16),
                   static_cast<char>(type >> 8), static_cast<char>(type)};
  return StringUtils::Trim(name);
}
} // namespace

@implementation KODIAVPlayerController
{
  KODIFairPlayKeySession* m_keySession;
  AVPlayerItemLegibleOutput* m_legible;
  AVPlayerLayer* m_layer;
  id m_timeObserver;
  bool m_observing;
  float m_rate;
#if defined(TARGET_DARWIN_OSX)
  NSWindow* m_window; // Kodi's window
  KODIAVPlayerView* m_view;
  NSView* m_glContent;
  BOOL m_savedWindowOpaque;
  NSColor* m_savedWindowBackground;
#else
  UIView* m_glView;
#endif
}

- (instancetype)initWithURL:(NSURL*)url
                    headers:(NSDictionary<NSString*, NSString*>*)headers
                 keySession:(KODIFairPlayKeySession*)keySession
{
  self = [super init];
  if (self)
  {
    m_keySession = keySession;
    // Undocumented, but the only way to set request headers for playlists and segments.
    NSDictionary* options = headers.count ? @{@"AVURLAssetHTTPHeaderFieldsKey" : headers} : nil;
    AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:options];
    [m_keySession addAsset:asset];
    _item = [AVPlayerItem playerItemWithAsset:asset];
    // Kodi draws the subtitles, so that its subtitle settings apply
    m_legible = [[AVPlayerItemLegibleOutput alloc] init];
    m_legible.suppressesPlayerRendering = YES;
    [m_legible setDelegate:self queue:dispatch_get_main_queue()];
    [_item addOutput:m_legible];
    _player = [AVPlayer playerWithPlayerItem:_item];
  }
  return self;
}

- (void)legibleOutput:(AVPlayerItemLegibleOutput*)output
    didOutputAttributedStrings:(NSArray<NSAttributedString*>*)strings
           nativeSampleBuffers:(NSArray*)nativeSampleBuffers
                   forItemTime:(CMTime)itemTime
{
  if (self.onCue)
    self.onCue(CMTimeGetSeconds(itemTime), strings);
}

- (void)outputSequenceWasFlushed:(AVPlayerItemOutput*)output
{
  if (self.onCueFlush)
    self.onCueFlush();
}

- (void)setCueAdvance:(double)seconds
{
  m_legible.advanceIntervalForDelegateInvocation = seconds;
}

- (void)start
{
  m_layer = [AVPlayerLayer playerLayerWithPlayer:_player];
  m_layer.videoGravity = AVLayerVideoGravityResizeAspect;

#if defined(TARGET_DARWIN_OSX)
  NSView* content = nil;
  for (NSWindow* window in NSApp.windows)
  {
    if ([window.contentView isKindOfClass:[OSXGLView class]])
      content = window.contentView;
  }
  // The video view goes below Kodi's GL view, as a sibling in the same window, and the GL
  // surface is made transparent, so the GUI is drawn over the video the way it is on iOS and
  // tvOS. Protected video cannot be read back into the GL view, so it can only be layered.
  m_glContent = content;
  m_window = content.window;
  m_savedWindowOpaque = m_window.opaque;
  m_savedWindowBackground = m_window.backgroundColor;

  m_view = [[KODIAVPlayerView alloc] initWithFrame:content.frame];
  m_view.layer = m_layer;
  m_view.wantsLayer = YES;
  m_view.layer.backgroundColor = NSColor.blackColor.CGColor;
  [content.superview addSubview:m_view positioned:NSWindowBelow relativeTo:content];
  // Resizing keeps the offset from the title bar, which full screen removes and adds back
  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(glContentFrameDidChange:)
                                             name:NSViewFrameDidChangeNotification
                                           object:content];

  m_window.opaque = NO;
  m_window.backgroundColor = NSColor.blackColor;
  [self setGLSurfaceOpaque:NO];
#else
  UIView* root = g_xbmcController.view;
  m_glView = g_xbmcController.glView;
  m_layer.frame = root.bounds;
  if (m_glView)
  {
    [root.layer insertSublayer:m_layer below:m_glView.layer];
    m_glView.opaque = NO;
    m_glView.layer.opaque = NO;
  }
  else
    [root.layer addSublayer:m_layer];
#endif

  [_item addObserver:self
          forKeyPath:NSStringFromSelector(@selector(status))
             options:NSKeyValueObservingOptionInitial | NSKeyValueObservingOptionNew
             context:nil];
  [_player
      addObserver:self
       forKeyPath:NSStringFromSelector(@selector(outputObscuredDueToInsufficientExternalProtection))
          options:NSKeyValueObservingOptionInitial
          context:nil];
  m_observing = true;
  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(itemDidEnd:)
                                             name:AVPlayerItemDidPlayToEndTimeNotification
                                           object:_item];
  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(itemDidFail:)
                                             name:AVPlayerItemFailedToPlayToEndTimeNotification
                                           object:_item];
#if !defined(TARGET_DARWIN_OSX)
  if (@available(iOS 15.0, tvOS 15.0, *))
    [NSNotificationCenter.defaultCenter addObserver:self
                                           selector:@selector(rateDidChange:)
                                               name:AVPlayerRateDidChangeNotification
                                             object:_player];
#endif

  __weak KODIAVPlayerController* weakSelf = self;
  void (^reportTime)(CMTime) = ^(CMTime time) {
    KODIAVPlayerController* strongSelf = weakSelf;
    if (!strongSelf || !strongSelf.onTime || !CMTIME_IS_NUMERIC(time))
      return;
    const CMTime duration = strongSelf.item.duration;
    strongSelf.onTime(
        static_cast<int64_t>(CMTimeGetSeconds(time) * 1000),
        CMTIME_IS_NUMERIC(duration) ? static_cast<int64_t>(CMTimeGetSeconds(duration) * 1000) : 0);
  };
  // The time is shown in whole seconds; subtitles read the player's own time.
  m_timeObserver = [_player addPeriodicTimeObserverForInterval:CMTimeMake(1, 4)
                                                         queue:dispatch_get_main_queue()
                                                    usingBlock:reportTime];
}

- (void)stop
{
  if (m_timeObserver)
  {
    [_player removeTimeObserver:m_timeObserver];
    m_timeObserver = nil;
  }
  if (m_observing)
  {
    [_item removeObserver:self forKeyPath:NSStringFromSelector(@selector(status))];
    [_player removeObserver:self
                 forKeyPath:NSStringFromSelector(
                                @selector(outputObscuredDueToInsufficientExternalProtection))];
    m_observing = false;
  }
  [NSNotificationCenter.defaultCenter removeObserver:self];
  m_rate = 0;
  self.onReady = nil;
  self.onEnded = nil;
  self.onFailed = nil;
  self.onTime = nil;
  self.onCue = nil;
  self.onCueFlush = nil;

  [_player pause];
  [_player replaceCurrentItemWithPlayerItem:nil];
  [m_keySession invalidate];

#if defined(TARGET_DARWIN_OSX)
  [m_view removeFromSuperview];
  m_view = nil;
  m_window.opaque = m_savedWindowOpaque;
  m_window.backgroundColor = m_savedWindowBackground;
  [self setGLSurfaceOpaque:YES];
  m_glContent = nil;
  m_window = nil;
#else
  [m_layer removeFromSuperlayer];
  if (m_glView)
  {
    m_glView.layer.opaque = YES;
    m_glView.opaque = YES;
    m_glView = nil;
  }
#endif
  m_layer = nil;
}

#if defined(TARGET_DARWIN_OSX)
- (void)glContentFrameDidChange:(NSNotification*)notification
{
  m_view.frame = m_glContent.frame;
}

- (void)setGLSurfaceOpaque:(BOOL)opaque
{
  if (![m_glContent respondsToSelector:@selector(openGLContext)])
    return;
  NSOpenGLContext* context = [(NSOpenGLView*)m_glContent openGLContext];
  GLint value = opaque ? 1 : 0;
  [context setValues:&value forParameter:NSOpenGLContextParameterSurfaceOpacity];
}
#endif

- (StreamDetails)publishStreamInfo
{
  // What the player process info dialog shows. AVPlayer decodes in the system, so this is
  // what the item reports rather than what a decoder chose.
  StreamDetails details;
  CDataCacheCore& cache = CServiceBroker::GetDataCacheCore();
  const CGSize size = _item.presentationSize;
  if (size.width > 0 && size.height > 0)
  {
    details.width = static_cast<int>(size.width);
    details.height = static_cast<int>(size.height);
    cache.SetVideoDimensions(static_cast<int>(size.width), static_cast<int>(size.height));
    cache.SetVideoDAR(static_cast<float>(size.width / size.height));
  }
  for (AVPlayerItemTrack* track in _item.tracks)
  {
    AVAssetTrack* assetTrack = track.assetTrack;
    if (!track.enabled || !assetTrack)
      continue;
    CMFormatDescriptionRef format =
        assetTrack.formatDescriptions.count
            ? (__bridge CMFormatDescriptionRef)assetTrack.formatDescriptions.firstObject
            : nullptr;
    if ([assetTrack.mediaType isEqualToString:AVMediaTypeVideo])
    {
      if (format)
        details.videoCodec = CodecName(CMFormatDescriptionGetMediaSubType(format));
      if (assetTrack.nominalFrameRate > 0)
        cache.SetVideoFps(assetTrack.nominalFrameRate);
    }
    else if ([assetTrack.mediaType isEqualToString:AVMediaTypeAudio] && format)
    {
      const AudioStreamBasicDescription* asbd =
          CMAudioFormatDescriptionGetStreamBasicDescription(format);
      if (asbd)
      {
        details.audioCodec = CodecName(asbd->mFormatID);
        details.channels = static_cast<int>(asbd->mChannelsPerFrame);
        details.sampleRate = static_cast<int>(asbd->mSampleRate);
        details.bitsPerSample = static_cast<int>(asbd->mBitsPerChannel);
        cache.SetAudioSampleRate(static_cast<int>(asbd->mSampleRate));
        cache.SetAudioChannels(std::to_string(asbd->mChannelsPerFrame) + " channels");
        if (asbd->mBitsPerChannel > 0)
          cache.SetAudioBitsPerSample(static_cast<int>(asbd->mBitsPerChannel));
      }
    }
  }
  AVPlayerItemAccessLogEvent* event = _item.accessLog.events.lastObject;
  if (event && event.indicatedBitrate > 0)
    cache.SetVideoLiveBitRate(static_cast<int>(event.indicatedBitrate));
  return details;
}

- (AVMediaSelectionGroup*)groupForCharacteristic:(AVMediaCharacteristic)characteristic
{
  return [_item.asset mediaSelectionGroupForMediaCharacteristic:characteristic];
}

- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id>*)change
                       context:(void*)context
{
  if (object == _player)
  {
    // Screen sharing and unprotected displays make the system blank the video.
    const bool obscured = _player.outputObscuredDueToInsufficientExternalProtection;
    CLog::Log(LOGINFO, "CAVPlayerDarwin: video output obscured by content protection: {}",
              obscured ? "yes" : "no");
    if (obscured)
    {
      const CLocalizeStrings& strings =
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, strings.Get(40872),
                                            strings.Get(40873));
    }
    return;
  }

  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.item.status == AVPlayerItemStatusReadyToPlay && self.onReady)
    {
      self.onReady();
      self.onReady = nil;
    }
    else if (self.item.status == AVPlayerItemStatusFailed && self.onFailed)
    {
      self.onFailed(self.item.error);
      self.onFailed = nil;
    }
  });
}

- (void)itemDidEnd:(NSNotification*)notification
{
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.onEnded)
      self.onEnded();
  });
}

- (void)itemDidFail:(NSNotification*)notification
{
  // Posted on any thread; onFailed is cleared on the main thread.
  NSError* error = notification.userInfo[AVPlayerItemFailedToPlayToEndTimeErrorKey];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.onFailed)
    {
      self.onFailed(error);
      self.onFailed = nil;
    }
  });
}

- (void)setRate:(float)rate
{
  m_rate = rate;
  _player.rate = rate;
}

#if !defined(TARGET_DARWIN_OSX)
// After a resume the player can report that it plays while its time stands still. Pausing it
// gets it resumed once more.
- (void)pauseIfStalledAt:(CMTime)last checks:(int)checks
{
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (checks == 0 || self->m_rate == 0 || self.player.rate == 0)
      return;
    const CMTime time = self.player.currentTime;
    if (self.player.timeControlStatus == AVPlayerTimeControlStatusPlaying &&
        CMTimeCompare(time, last) == 0)
      [self.player pause];
    else
      [self pauseIfStalledAt:time checks:checks - 1];
  });
}

// Kodi's audio sink deactivates the audio session of the app while it opens, for a GUI sound for
// example, and the system pauses the player for that without naming a reason.
- (void)rateDidChange:(NSNotification*)notification
{
  if (@available(iOS 15.0, tvOS 15.0, *))
  {
    NSString* reason = notification.userInfo[AVPlayerRateDidChangeReasonKey];
    if ([reason isEqualToString:AVPlayerRateDidChangeReasonSetRateFailed] ||
        [reason isEqualToString:AVPlayerRateDidChangeReasonAppBackgrounded])
      return;
  }
  // Not before the sink is open, it cannot deactivate the session of a playing player
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (self->m_rate == 0 || self.player.rate != 0)
      return;
    CLog::Log(LOGINFO, "CAVPlayerDarwin: resuming after the system paused playback");
    self.player.rate = self->m_rate;
    [self pauseIfStalledAt:self.player.currentTime checks:5];
  });
}
#endif

@end
