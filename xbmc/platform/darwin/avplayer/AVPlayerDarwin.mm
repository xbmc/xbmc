/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AVPlayerDarwin.h"

#include "AVPlayerSubtitles.h"
#include "FairPlayConfig.h"
#import "FairPlayKeySession.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/DataCacheCore.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "interfaces/AnnouncementManager.h"
#include "language/Language.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#import <AVFoundation/AVFoundation.h>

#if defined(TARGET_DARWIN_OSX)
#import <AppKit/AppKit.h>
#elif defined(TARGET_DARWIN_TVOS)
#import "platform/darwin/tvos/XBMCController.h"
#else
#import "platform/darwin/ios/XBMCController.h"
#endif

namespace
{
constexpr const char* PROP_MANIFEST_HEADERS = "avplayer.manifest_headers";
constexpr const char* PROP_STREAM_HEADERS = "avplayer.stream_headers";

struct MediaOption
{
  std::string name;
  std::string language;
  int flags{StreamFlags::FLAG_NONE};
};

struct StreamDetails
{
  int width{0};
  int height{0};
  std::string videoCodec;
  std::string audioCodec;
  int channels{0};
  int sampleRate{0};
  int bitsPerSample{0};

  bool operator==(const StreamDetails&) const = default;
};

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

void RunOnMain(dispatch_block_t block)
{
  if (NSThread.isMainThread)
    block();
  else
    dispatch_sync(dispatch_get_main_queue(), block);
}

std::vector<MediaOption> ToOptions(AVMediaSelectionGroup* group)
{
  std::vector<MediaOption> options;
  for (AVMediaSelectionOption* option in group.options)
  {
    MediaOption mediaOption;
    mediaOption.name = option.displayName.UTF8String ?: "";
    mediaOption.language = option.extendedLanguageTag.UTF8String ?: "";
    if ([option hasMediaCharacteristic:AVMediaCharacteristicContainsOnlyForcedSubtitles])
      mediaOption.flags |= StreamFlags::FLAG_FORCED;
    if ([option
            hasMediaCharacteristic:AVMediaCharacteristicTranscribesSpokenDialogForAccessibility] &&
        [option hasMediaCharacteristic:AVMediaCharacteristicDescribesMusicAndSoundForAccessibility])
      mediaOption.flags |= StreamFlags::FLAG_HEARING_IMPAIRED;
    options.emplace_back(std::move(mediaOption));
  }
  return options;
}

// With the video in a layer of its own the GUI is only drawn when it changed, and it does not
// know when a subtitle did.
void RedrawGUI()
{
  static KODI::MESSAGING::ThreadMessageCallback callback{[](void*)
                                                         {
                                                           if (CGUIComponent* gui =
                                                                   CServiceBroker::GetGUI())
                                                             gui->GetWindowManager().MarkDirty();
                                                         },
                                                         nullptr};
  if (const auto messenger = CServiceBroker::GetAppMessenger())
    messenger->PostMsg(TMSG_CALLBACK, -1, -1, &callback);
}

// Paced for a 60 Hz display, because drawing the GUI is not always held back by the display
void RedrawGUILater()
{
  static std::atomic<bool> pending{false};
  if (pending.exchange(true))
    return;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 60), dispatch_get_main_queue(), ^{
    pending = false;
    RedrawGUI();
  });
}
} // namespace

#if defined(TARGET_DARWIN_OSX)
// Input stays with the Kodi view underneath.
@interface KODIAVPlayerView : NSView
@end

@implementation KODIAVPlayerView
- (NSView*)hitTest:(NSPoint)point
{
  return nil;
}
@end
#endif

namespace
{
// Text of the cues to show together, with ASS override tags for their styles
std::string ToAss(NSArray<NSAttributedString*>* strings)
{
  std::string text;
  for (NSAttributedString* string in strings)
  {
    __block std::string line;
    [string
        enumerateAttributesInRange:NSMakeRange(0, string.length)
                           options:0
                        usingBlock:^(NSDictionary<NSAttributedStringKey, id>* attributes,
                                     NSRange range, BOOL* stop) {
                          std::string run = [string.string substringWithRange:range].UTF8String;
                          StringUtils::Replace(run, "{", "\\{");
                          const bool italic =
                              [attributes[(__bridge NSString*)kCMTextMarkupAttribute_ItalicStyle]
                                  boolValue];
                          const bool bold =
                              [attributes[(__bridge NSString*)kCMTextMarkupAttribute_BoldStyle]
                                  boolValue];
                          if (italic)
                            run = "{\\i1}" + run + "{\\i0}";
                          if (bold)
                            run = "{\\b1}" + run + "{\\b0}";
                          line += run;
                        }];
    StringUtils::Trim(line);
    if (line.empty())
      continue;
    if (!text.empty())
      text += "\n";
    text += line;
  }
  StringUtils::Replace(text, "\r", "");
  StringUtils::Replace(text, "\n", "\\N");
  return text;
}
} // namespace

@interface KODIAVPlayerController : NSObject <AVPlayerItemLegibleOutputPushDelegate>

@property(nonatomic, readonly) AVPlayer* player;
@property(nonatomic, readonly) AVPlayerItem* item;
@property(nonatomic, copy) void (^onReady)(void);
@property(nonatomic, copy) void (^onEnded)(void);
@property(nonatomic, copy) void (^onFailed)(NSError* error);
@property(nonatomic, copy) void (^onTime)(int64_t current, int64_t total);
@property(nonatomic, copy) void (^onCue)(double seconds, NSArray<NSAttributedString*>* strings);
@property(nonatomic, copy) void (^onCueFlush)(void);

- (instancetype)initWithURL:(NSURL*)url
                    headers:(NSDictionary<NSString*, NSString*>*)headers
                 keySession:(KODIFairPlayKeySession*)keySession;
- (void)start;
- (void)stop;
- (void)setRate:(float)rate;
- (void)setCueAdvance:(double)seconds;
- (AVMediaSelectionGroup*)groupForCharacteristic:(AVMediaCharacteristic)characteristic;
- (StreamDetails)publishStreamInfo;

@end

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
    if ([window.contentView isKindOfClass:NSClassFromString(@"OSXGLView")])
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
  m_view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  [content.superview addSubview:m_view positioned:NSWindowBelow relativeTo:content];

  m_window.opaque = NO;
  m_window.backgroundColor = NSColor.blackColor;
  [self setGLSurfaceOpaque:NO];
#else
  UIView* root = g_xbmcController.view;
  for (UIView* view in root.subviews)
  {
    if ([view.layer isKindOfClass:CAEAGLLayer.class])
      m_glView = view;
  }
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

  [_item addObserver:self forKeyPath:@"status" options:NSKeyValueObservingOptionNew context:nil];
  [_player addObserver:self
            forKeyPath:@"outputObscuredDueToInsufficientExternalProtection"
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
  m_timeObserver = [_player
      addPeriodicTimeObserverForInterval:CMTimeMake(1, 4)
                                   queue:dispatch_get_main_queue()
                              usingBlock:^(CMTime time) {
                                KODIAVPlayerController* strongSelf = weakSelf;
                                if (!strongSelf || !strongSelf.onTime)
                                  return;
                                const CMTime duration = strongSelf.item.duration;
                                strongSelf.onTime(
                                    static_cast<int64_t>(CMTimeGetSeconds(time) * 1000),
                                    CMTIME_IS_NUMERIC(duration)
                                        ? static_cast<int64_t>(CMTimeGetSeconds(duration) * 1000)
                                        : 0);
                              }];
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
    [_item removeObserver:self forKeyPath:@"status"];
    [_player removeObserver:self forKeyPath:@"outputObscuredDueToInsufficientExternalProtection"];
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
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, strings.Get(40869),
                                            strings.Get(40870));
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
      self.onFailed(self.item.error);
  });
}

- (void)itemDidEnd:(NSNotification*)notification
{
  if (self.onEnded)
    self.onEnded();
}

- (void)itemDidFail:(NSNotification*)notification
{
  if (self.onFailed)
    self.onFailed(notification.userInfo[AVPlayerItemFailedToPlayToEndTimeErrorKey]);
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

struct CAVPlayerDarwin::Impl
{
  KODIAVPlayerController* controller{nil};
  CAVPlayerSubtitles subtitleFiles;
  std::string path;
  std::atomic<bool> playing{false};
  std::atomic<bool> paused{false};
  std::atomic<int64_t> time{0};
  std::atomic<int64_t> totalTime{0};

  std::mutex optionsMutex;
  std::vector<MediaOption> audio;
  std::vector<MediaOption> subtitles;
  StreamDetails details;
  int audioIndex{-1};
  // Counts the streams of the item first, then the subtitle files
  int subtitleIndex{-1};
  bool subtitleVisible{false};

  void Update(const StreamDetails& current)
  {
    std::unique_lock lock(optionsMutex);
    if (current == details)
      return;
    details = current;
    // GUI labels are refreshed only on these signals
    CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
    CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  }

  void Select(AVMediaCharacteristic characteristic, int index)
  {
    KODIAVPlayerController* target = controller;
    dispatch_async(dispatch_get_main_queue(), ^{
      AVMediaSelectionGroup* group = [target groupForCharacteristic:characteristic];
      if (!group)
        return;
      AVMediaSelectionOption* option = nil;
      if (index >= 0 && index < static_cast<int>(group.options.count))
        option = group.options[index];
      [target.item selectMediaOption:option inMediaSelectionGroup:group];
    });
  }

  void ShowSubtitle()
  {
    int stream = -1;
    int file = -1;
    {
      std::unique_lock lock(optionsMutex);
      const int streams = static_cast<int>(subtitles.size());
      if (subtitleVisible && subtitleIndex >= streams)
        file = subtitleIndex - streams;
      else if (subtitleVisible)
        stream = subtitleIndex;
    }
    Select(AVMediaCharacteristicLegible, stream);
    subtitleFiles.FlushCues();
    if (stream >= 0)
      subtitleFiles.SelectCues();
    else
      subtitleFiles.Select(file);
    CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
    RedrawGUI();
  }

  void SeekTo(int64_t ms)
  {
    KODIAVPlayerController* target = controller;
    dispatch_async(dispatch_get_main_queue(), ^{
      [target.player seekToTime:CMTimeMake(ms, 1000)];
    });
  }
};

CAVPlayerDarwin::CAVPlayerDarwin(IPlayerCallback& callback)
  : IPlayer(callback),
    m_impl(std::make_unique<Impl>())
{
}

CAVPlayerDarwin::~CAVPlayerDarwin()
{
  CloseFile();
}

bool CAVPlayerDarwin::Handles(const CFileItem& item)
{
  return KODI::DARWIN::FairPlayConfig::FromItem(item).has_value();
}

bool CAVPlayerDarwin::OpenFile(const CFileItem& file, const CPlayerOptions& options)
{
  CloseFile(true);

  const auto config = KODI::DARWIN::FairPlayConfig::FromItem(file);
  if (!config)
  {
    CLog::Log(LOGERROR, "CAVPlayerDarwin: no FairPlay configuration on the item");
    return false;
  }

  const CURL url(file.GetDynPath());
  std::map<std::string, std::string> headers;
  url.GetProtocolOptions(headers);
  for (const char* property : {PROP_MANIFEST_HEADERS, PROP_STREAM_HEADERS})
  {
    for (const auto& [name, value] :
         KODI::DARWIN::ParseHeaderString(file.GetProperty(property).asString()))
      headers[name] = value;
  }

  // Playlists and segments go out as Safari, whatever the add-on's own requests use.
  NSMutableDictionary<NSString*, NSString*>* nsHeaders = [NSMutableDictionary dictionary];
  for (const auto& [name, value] : headers)
  {
    if (!StringUtils::EqualsNoCase(name, "User-Agent"))
      nsHeaders[@(name.c_str())] = @(value.c_str());
  }
  nsHeaders[@"User-Agent"] = @(KODI::DARWIN::FAIRPLAY_USER_AGENT);

  // The path as the add-on gave it, minus any "|headers" suffix. Rebuilding it through CURL
  // re-encodes the query, which breaks signed URLs such as Apple TV+'s.
  std::string path = file.GetDynPath();
  if (const size_t pipe = path.find('|'); pipe != std::string::npos)
    path.erase(pipe);
  NSURL* nsUrl = [NSURL URLWithString:@(path.c_str())];
  if (!nsUrl)
    nsUrl = [NSURL URLWithString:@(url.GetWithoutOptions().c_str())];
  if (!nsUrl)
  {
    CLog::Log(LOGERROR, "CAVPlayerDarwin: invalid URL");
    return false;
  }

  Impl* impl = m_impl.get();
  IPlayerCallback* callback = &m_callback;
  const CFileItem item(file);
  const double startTime = options.starttime;

  RunOnMain(^{
    KODIFairPlayKeySession* keySession = [[KODIFairPlayKeySession alloc] initWithConfig:*config];
    KODIAVPlayerController* controller = [[KODIAVPlayerController alloc] initWithURL:nsUrl
                                                                             headers:nsHeaders
                                                                          keySession:keySession];
    __weak KODIAVPlayerController* weakController = controller;

    controller.onReady = ^{
      KODIAVPlayerController* ready = weakController;
      if (!ready)
        return;
      AVMediaSelectionGroup* audio = [ready groupForCharacteristic:AVMediaCharacteristicAudible];
      AVMediaSelectionGroup* subtitles =
          [ready groupForCharacteristic:AVMediaCharacteristicLegible];
      AVMediaSelection* selection = ready.item.currentMediaSelection;
      AVMediaSelectionOption* audioOption =
          audio ? [selection selectedMediaOptionInMediaSelectionGroup:audio] : nil;
      AVMediaSelectionOption* subtitleOption =
          subtitles ? [selection selectedMediaOptionInMediaSelectionGroup:subtitles] : nil;
      {
        std::unique_lock lock(impl->optionsMutex);
        const int file = impl->subtitleIndex - static_cast<int>(impl->subtitles.size());
        impl->audio = ToOptions(audio);
        impl->subtitles = ToOptions(subtitles);
        impl->audioIndex =
            audioOption ? static_cast<int>([audio.options indexOfObject:audioOption]) : -1;
        if (impl->subtitleVisible && file >= 0)
        {
          impl->subtitleIndex = static_cast<int>(impl->subtitles.size()) + file;
        }
        else
        {
          impl->subtitleIndex =
              subtitleOption ? static_cast<int>([subtitles.options indexOfObject:subtitleOption])
                             : -1;
          impl->subtitleVisible = subtitleOption != nil;
        }
      }
      impl->ShowSubtitle();
      CDataCacheCore& cache = CServiceBroker::GetDataCacheCore();
      cache.SetVideoDecoderName("AVPlayer (FairPlay)", true);
      cache.SetAudioDecoderName("AVPlayer");
      impl->Update([ready publishStreamInfo]);
      if (startTime > 0)
        [ready.player seekToTime:CMTimeMakeWithSeconds(startTime, 1000)];
      [ready setRate:1.0f];
      callback->OnAVStarted(item);
    };
    controller.onCue = ^(double seconds, NSArray<NSAttributedString*>* strings) {
      impl->subtitleFiles.Cue(seconds, ToAss(strings));
    };
    controller.onCueFlush = ^{
      impl->subtitleFiles.FlushCues();
    };
    controller.onEnded = ^{
      impl->playing = false;
      callback->OnPlayBackEnded();
    };
    controller.onFailed = ^(NSError* error) {
      CLog::Log(LOGERROR, "CAVPlayerDarwin: playback failed: {}",
                error ? error.description.UTF8String : "unknown error");
      // The error itself does not say which request failed; the item's error log does.
      KODIAVPlayerController* failed = weakController;
      for (AVPlayerItemErrorLogEvent* event in failed.item.errorLog.events)
      {
        NSURLComponents* uri = [NSURLComponents componentsWithString:event.URI ?: @""];
        uri.query = nil; // may carry tokens
        CLog::Log(LOGERROR, "CAVPlayerDarwin: request failed: {} {} {} ({})", event.errorStatusCode,
                  event.errorDomain.UTF8String ?: "", uri.string.UTF8String ?: "",
                  event.errorComment.UTF8String ?: "");
      }
      const CLocalizeStrings& strings =
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      NSString* reason = error.localizedFailureReason ?: error.localizedDescription;
      // Errors of the key session carry no localized text.
      if ([error.domain isEqualToString:@"tv.kodi.fairplay"] || !reason)
        reason = @(strings.Get(40871).c_str());
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, strings.Get(40869),
                                            reason.UTF8String);
      impl->playing = false;
      callback->OnPlayBackError();
    };
    controller.onTime = ^(int64_t current, int64_t total) {
      impl->time = current;
      impl->totalTime = total;
      CServiceBroker::GetDataCacheCore().SetPlayTimes(0, current, 0, total);
      impl->Update([weakController publishStreamInfo]);
    };

    impl->controller = controller;
    [controller start];
  });

  m_impl->path = file.GetDynPath();
  std::string key = "subtitle:1";
  for (int i = 1; file.HasProperty(key); key = StringUtils::Format("subtitle:{}", ++i))
    m_impl->subtitleFiles.Add(m_impl->path, file.GetProperty(key).asString());
  // A file is shown from the start when it is in the preferred subtitle language. Otherwise the
  // selection the system makes among the streams of the item stands.
  const KODI::LANGUAGE::CLanguage& language = KODI::LANGUAGE::CLanguage::GetInstance();
  const KODI::LANGUAGE::CLanguagePreference& preference = language.SubtitlePreference();
  const bool wanted = !preference.Is(KODI::LANGUAGE::CLanguagePreference::Kind::Off) &&
                      !preference.Is(KODI::LANGUAGE::CLanguagePreference::Kind::ForcedOnly);
  for (int i = 0; wanted && i < m_impl->subtitleFiles.Count(); ++i)
  {
    SubtitleStreamInfo info;
    m_impl->subtitleFiles.GetInfo(i, info);
    if (!info.language.Matches(language.Subtitle()))
      continue;
    {
      std::unique_lock lock(m_impl->optionsMutex);
      m_impl->subtitleIndex = static_cast<int>(m_impl->subtitles.size()) + i;
      m_impl->subtitleVisible = true;
    }
    m_impl->ShowSubtitle();
    break;
  }

  m_impl->playing = true;
  m_impl->paused = false;
  // The video is a layer of its own, so the GUI has to be drawn over it with a clear background.
  CServiceBroker::GetDataCacheCore().SetVideoRender(true);
  CServiceBroker::GetDataCacheCore().SetSpeed(1.0f, 1.0f);
  m_callback.OnPlayBackStarted(file);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
  return true;
}

bool CAVPlayerDarwin::CloseFile(bool reopen)
{
  if (!m_impl->controller)
    return true;

  Impl* impl = m_impl.get();
  RunOnMain(^{
    [impl->controller stop];
    impl->controller = nil;
  });

  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->audio.clear();
    m_impl->subtitles.clear();
    m_impl->audioIndex = -1;
    m_impl->subtitleIndex = -1;
    m_impl->subtitleVisible = false;
    m_impl->details = {};
  }

  m_impl->subtitleFiles.Clear();
  CServiceBroker::GetDataCacheCore().Reset();
  // A stop reported for a replaced item is handled once the new item plays, and can stop it.
  if (m_impl->playing.exchange(false) && !reopen)
    m_callback.OnPlayBackStopped();
  return true;
}

void CAVPlayerDarwin::AddSubtitle(const std::string& strSubPath)
{
  const int file = m_impl->subtitleFiles.Add(m_impl->path, strSubPath);
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleIndex = static_cast<int>(m_impl->subtitles.size()) + file;
    m_impl->subtitleVisible = true;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::Render(bool clear, uint32_t alpha, bool gui)
{
  KODIAVPlayerController* controller = m_impl->controller;
  if (!gui || !m_impl->playing || !controller)
    return;
  const CGSize size = controller.item.presentationSize;
  m_impl->subtitleFiles.Render(CMTimeGetSeconds(controller.player.currentTime),
                               static_cast<float>(size.width), static_cast<float>(size.height));
  if (GetSubtitleVisible())
    RedrawGUILater();
}

bool CAVPlayerDarwin::IsPlaying() const
{
  return m_impl->playing;
}

void CAVPlayerDarwin::Pause()
{
  SetSpeed(m_impl->paused ? 1.0f : 0.0f);
}

void CAVPlayerDarwin::SetSpeed(float speed)
{
  if (!m_impl->controller)
    return;

  const bool wasPaused = m_impl->paused.exchange(speed == 0.0f);
  KODIAVPlayerController* controller = m_impl->controller;
  dispatch_async(dispatch_get_main_queue(), ^{
    [controller setRate:speed];
  });
  CServiceBroker::GetDataCacheCore().SetSpeed(1.0f, speed);

  if (speed == 0.0f && !wasPaused)
    m_callback.OnPlayBackPaused();
  else if (speed != 0.0f && wasPaused)
    m_callback.OnPlayBackResumed();
}

void CAVPlayerDarwin::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  int seconds;
  if (bLargeStep)
    seconds = bPlus ? advancedSettings->m_videoTimeSeekForwardBig
                    : advancedSettings->m_videoTimeSeekBackwardBig;
  else
    seconds = bPlus ? advancedSettings->m_videoTimeSeekForward
                    : advancedSettings->m_videoTimeSeekBackward;
  SeekTimeRelative(static_cast<int64_t>(seconds) * 1000);
}

void CAVPlayerDarwin::SeekPercentage(float fPercent)
{
  SeekTime(static_cast<int64_t>(m_impl->totalTime * static_cast<double>(fPercent) / 100.0));
}

void CAVPlayerDarwin::SeekTime(int64_t iTime)
{
  if (!m_impl->controller)
    return;

  const int64_t offset = iTime - m_impl->time;
  m_impl->SeekTo(iTime);
  m_impl->time = iTime;
  CServiceBroker::GetDataCacheCore().SeekFinished(offset);
  m_callback.OnPlayBackSeek(iTime, offset);
}

bool CAVPlayerDarwin::SeekTimeRelative(int64_t iTime)
{
  SeekTime(std::max<int64_t>(0, m_impl->time + iTime));
  return true;
}

void CAVPlayerDarwin::SetMute(bool bOnOff)
{
  KODIAVPlayerController* controller = m_impl->controller;
  dispatch_async(dispatch_get_main_queue(), ^{
    controller.player.muted = bOnOff;
  });
}

void CAVPlayerDarwin::SetVolume(float volume)
{
  KODIAVPlayerController* controller = m_impl->controller;
  dispatch_async(dispatch_get_main_queue(), ^{
    controller.player.volume = volume;
  });
}

int CAVPlayerDarwin::GetAudioStreamCount() const
{
  std::unique_lock lock(m_impl->optionsMutex);
  return static_cast<int>(m_impl->audio.size());
}

int CAVPlayerDarwin::GetAudioStream()
{
  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->audioIndex;
}

void CAVPlayerDarwin::SetAudioStream(int iStream)
{
  {
    std::unique_lock lock(m_impl->optionsMutex);
    if (iStream < 0 || iStream >= static_cast<int>(m_impl->audio.size()))
      return;
    m_impl->audioIndex = iStream;
  }
  m_impl->Select(AVMediaCharacteristicAudible, iStream);
}

void CAVPlayerDarwin::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  std::unique_lock lock(m_impl->optionsMutex);
  if (index == CURRENT_STREAM)
    index = m_impl->audioIndex;
  if (index < 0 || index >= static_cast<int>(m_impl->audio.size()))
    return;
  info.valid = true;
  info.name = m_impl->audio[index].name;
  info.language = KODI::LANGUAGE::CLanguageTag::Parse(m_impl->audio[index].language);
  // The item reports the format of the playing rendition only.
  if (index == m_impl->audioIndex)
  {
    info.codecName = m_impl->details.audioCodec;
    info.channels = m_impl->details.channels;
    info.samplerate = m_impl->details.sampleRate;
    info.bitspersample = m_impl->details.bitsPerSample;
  }
}

int CAVPlayerDarwin::GetVideoStream() const
{
  return GetVideoStreamCount() > 0 ? 0 : -1;
}

int CAVPlayerDarwin::GetVideoStreamCount() const
{
  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->details.width > 0 ? 1 : 0;
}

void CAVPlayerDarwin::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  std::unique_lock lock(m_impl->optionsMutex);
  const StreamDetails& details = m_impl->details;
  if (details.width <= 0 || details.height <= 0)
    return;
  info.valid = true;
  info.codecName = details.videoCodec;
  info.width = details.width;
  info.height = details.height;
  info.videoAspectRatio = static_cast<float>(details.width) / details.height;
}

int CAVPlayerDarwin::GetSubtitleCount() const
{
  std::unique_lock lock(m_impl->optionsMutex);
  return static_cast<int>(m_impl->subtitles.size()) + m_impl->subtitleFiles.Count();
}

int CAVPlayerDarwin::GetSubtitle()
{
  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->subtitleIndex;
}

void CAVPlayerDarwin::SetSubtitle(int iStream)
{
  if (iStream < 0 || iStream >= GetSubtitleCount())
    return;
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleIndex = iStream;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  std::unique_lock lock(m_impl->optionsMutex);
  if (index == CURRENT_STREAM)
    index = m_impl->subtitleIndex;
  const int streams = static_cast<int>(m_impl->subtitles.size());
  if (index >= streams)
  {
    m_impl->subtitleFiles.GetInfo(index - streams, info);
    return;
  }
  if (index < 0)
    return;
  info.valid = true;
  info.name = m_impl->subtitles[index].name;
  info.language = KODI::LANGUAGE::CLanguageTag::Parse(m_impl->subtitles[index].language);
  info.flags = static_cast<StreamFlags>(m_impl->subtitles[index].flags);
}

bool CAVPlayerDarwin::GetSubtitleVisible() const
{
  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->subtitleVisible;
}

void CAVPlayerDarwin::SetSubtitleVisible(bool bVisible)
{
  const bool any = GetSubtitleCount() > 0;
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleVisible = bVisible;
    if (bVisible && m_impl->subtitleIndex < 0 && any)
      m_impl->subtitleIndex = 0;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::SetSubTitleDelay(float fValue)
{
  m_impl->subtitleFiles.SetDelay(fValue);
  // The item gives a cue when it is due, which is too late for one that is shown early
  const double advance = fValue > 0 ? static_cast<double>(fValue) + 1.0 : 0.0;
  KODIAVPlayerController* controller = m_impl->controller;
  dispatch_async(dispatch_get_main_queue(), ^{
    [controller setCueAdvance:advance];
  });
}

float CAVPlayerDarwin::GetSubTitleDelay()
{
  return m_impl->subtitleFiles.GetDelay();
}

void CAVPlayerDarwin::SetSubtitleVerticalPosition(int value, bool save)
{
  m_impl->subtitleFiles.SetVerticalPosition(value, save);
}

CVideoSettings CAVPlayerDarwin::GetVideoSettings() const
{
  CVideoSettings settings;
  settings.m_SubtitleDelay = m_impl->subtitleFiles.GetDelay();
  settings.m_SubtitleOn = GetSubtitleVisible();
  return settings;
}

bool CAVPlayerDarwin::OnAction(const CAction& action)
{
  switch (action.GetID())
  {
    case ACTION_PLAYER_PROCESS_INFO:
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::ProcessInfo{}});
      return true;
    default:
      return false;
  }
}
