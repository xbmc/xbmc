/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

#import <AVFoundation/AVFoundation.h>

@class KODIFairPlayKeySession;

namespace KODI::DARWIN
{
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
} // namespace KODI::DARWIN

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
- (KODI::DARWIN::StreamDetails)publishStreamInfo;

@end
