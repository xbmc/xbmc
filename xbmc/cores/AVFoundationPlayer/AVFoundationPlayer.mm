/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AVFoundationPlayer.h"

#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "language/LanguageTag.h"
#include "utils/JSONVariantParser.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/Bookmark.h"
#include "windowing/GraphicContext.h"
#import "windowing/osx/WinSystemOSX.h"

#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <CoreMedia/CoreMedia.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace
{
void RunOnMainSync(dispatch_block_t block)
{
  if ([NSThread isMainThread])
    block();
  else
    dispatch_sync(dispatch_get_main_queue(), block);
}

NSDictionary<NSString*, NSString*>* ParseHeadersJSON(const std::string& jsonStr)
{
  if (jsonStr.empty())
    return @{};

  CVariant parsed;
  if (!CJSONVariantParser::Parse(jsonStr, parsed) || !parsed.isObject())
    return @{};

  NSMutableDictionary<NSString*, NSString*>* dict = [NSMutableDictionary dictionary];
  for (auto it = parsed.begin_map(); it != parsed.end_map(); ++it)
  {
    if (!it->second.isString())
      continue;
    NSString* k = [NSString stringWithUTF8String:it->first.c_str()];
    NSString* v = [NSString stringWithUTF8String:it->second.asString().c_str()];
    if (k && v && v.length > 0)
      dict[k] = v;
  }
  return dict;
}

NSData* FetchCertificateSync(NSString* certUrlStr, NSDictionary<NSString*, NSString*>* headers)
{
  NSURL* url = [NSURL URLWithString:certUrlStr];
  if (!url)
    return nil;

  NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:url];
  req.timeoutInterval = 15.0;
  for (NSString* key in headers)
    [req setValue:headers[key] forHTTPHeaderField:key];

  __block NSData* result = nil;
  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  [[NSURLSession.sharedSession
      dataTaskWithRequest:req
        completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
          NSHTTPURLResponse* http = (NSHTTPURLResponse*)response;
          if (!error && http.statusCode >= 200 && http.statusCode < 300 && data.length > 0)
            result = data;
          else
            CLog::Log(LOGERROR, "CAVFoundationPlayer: FairPlay cert download failed (HTTP {})",
                      static_cast<long>(http.statusCode));
          dispatch_semaphore_signal(sem);
        }] resume];
  dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 16 * NSEC_PER_SEC));
  return result;
}
} // namespace

// -----------------------------------------------------------------------------
// Official Apple FairPlay Streaming AVContentKeySessionDelegate
// -----------------------------------------------------------------------------

@interface KodiAVFairPlayDelegate : NSObject <AVContentKeySessionDelegate>
@property(nonatomic, strong) NSData* certData;
@property(nonatomic, strong) NSURL* licenseURL;
@property(nonatomic, strong) NSDictionary<NSString*, NSString*>* headers;
@property(nonatomic, copy) NSString* licenseBodyTemplate;
@property(nonatomic, copy) NSString* licenseContentType;
@property(nonatomic, copy) NSString* licenseJsonPath;
@property(nonatomic, copy) NSString* cidMode; // @"full" or @"stripped"
@end

@implementation KodiAVFairPlayDelegate

- (void)contentKeySession:(AVContentKeySession*)session
       didProvideContentKeyRequest:(AVContentKeyRequest*)keyRequest
{
  [self handleKeyRequest:keyRequest];
}

- (void)contentKeySession:(AVContentKeySession*)session
    didProvideRenewingContentKeyRequest:(AVContentKeyRequest*)keyRequest
{
  [self handleKeyRequest:keyRequest];
}

- (void)handleKeyRequest:(AVContentKeyRequest*)keyRequest
{
  NSString* skd = [keyRequest.identifier isKindOfClass:[NSString class]]
                      ? (NSString*)keyRequest.identifier
                      : nil;
  if (!skd || skd.length == 0)
  {
    NSError* err = [NSError errorWithDomain:@"KodiFairPlay"
                                       code:1
                                   userInfo:@{NSLocalizedDescriptionKey : @"Missing skd identifier"}];
    [keyRequest processContentKeyResponseError:err];
    return;
  }

  BOOL keepFullCid = [self.cidMode isEqualToString:@"full"];
  NSString* primaryStr = skd;
  if (!keepFullCid && [skd hasPrefix:@"skd://"])
    primaryStr = [skd substringFromIndex:6];

  NSData* primaryCid = [primaryStr dataUsingEncoding:NSUTF8StringEncoding];
  __weak KodiAVFairPlayDelegate* weakSelf = self;

  [keyRequest makeStreamingContentKeyRequestDataForApp:self.certData
                                     contentIdentifier:primaryCid
                                               options:nil
                                     completionHandler:^(NSData* spcData, NSError* error) {
                                       KodiAVFairPlayDelegate* strongSelf = weakSelf;
                                       if (!strongSelf)
                                         return;

                                       if (spcData.length > 0 && !error)
                                       {
                                         [strongSelf requestCKCWithSPC:spcData
                                                                   skd:skd
                                                            keyRequest:keyRequest];
                                         return;
                                       }

                                       if (![primaryStr isEqualToString:skd])
                                       {
                                         NSData* fullCid = [skd dataUsingEncoding:NSUTF8StringEncoding];
                                         [keyRequest
                                             makeStreamingContentKeyRequestDataForApp:strongSelf.certData
                                                                    contentIdentifier:fullCid
                                                                              options:nil
                                                                    completionHandler:^(NSData* spc2,
                                                                                        NSError* err2) {
                                                                      if (spc2.length > 0 && !err2)
                                                                      {
                                                                        [strongSelf requestCKCWithSPC:spc2
                                                                                                  skd:skd
                                                                                           keyRequest:keyRequest];
                                                                      }
                                                                      else
                                                                      {
                                                                        NSError* finalErr =
                                                                            err2 ?: [NSError
                                                                                        errorWithDomain:@"KodiFairPlay"
                                                                                                   code:2
                                                                                               userInfo:@{
                                                                                                 NSLocalizedDescriptionKey :
                                                                                                     @"Empty SPC"
                                                                                               }];
                                                                        CLog::Log(LOGERROR,
                                                                                  "CAVFoundationPlayer: SPC failed: {}",
                                                                                  finalErr.localizedDescription.UTF8String);
                                                                        [keyRequest processContentKeyResponseError:finalErr];
                                                                      }
                                                                    }];
                                       }
                                       else
                                       {
                                         NSError* finalErr =
                                             error ?: [NSError errorWithDomain:@"KodiFairPlay"
                                                                          code:2
                                                                      userInfo:@{
                                                                        NSLocalizedDescriptionKey :
                                                                            @"Empty SPC"
                                                                      }];
                                         CLog::Log(LOGERROR, "CAVFoundationPlayer: SPC failed: {}",
                                                   finalErr.localizedDescription.UTF8String);
                                         [keyRequest processContentKeyResponseError:finalErr];
                                       }
                                     }];
}

- (NSData*)extractCKCFromData:(NSData*)data
{
  if (!data || data.length == 0)
    return nil;

  // 1. JSON extraction (explicit dot-separated licenseJsonPath or standard keys)
  id jsonObj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  if ([jsonObj isKindOfClass:[NSDictionary class]])
  {
    NSDictionary* json = (NSDictionary*)jsonObj;
    NSMutableArray* candidates = [NSMutableArray array];

    if (self.licenseJsonPath.length > 0)
    {
      id cur = json;
      for (NSString* part in [self.licenseJsonPath componentsSeparatedByString:@"."])
      {
        if ([cur isKindOfClass:[NSDictionary class]])
          cur = ((NSDictionary*)cur)[part];
        else
        {
          cur = nil;
          break;
        }
      }
      if (cur)
        [candidates addObject:cur];
    }

    if (json[@"ckc"])
      [candidates addObject:json[@"ckc"]];
    if (json[@"license"])
      [candidates addObject:json[@"license"]];
    if (json[@"encodedLicenseResponse"])
      [candidates addObject:json[@"encodedLicenseResponse"]];
    if ([json[@"data"] isKindOfClass:[NSDictionary class]])
    {
      if (json[@"data"][@"ckc"])
        [candidates addObject:json[@"data"][@"ckc"]];
      if (json[@"data"][@"license"])
        [candidates addObject:json[@"data"][@"license"]];
    }

    for (id c in candidates)
    {
      if ([c isKindOfClass:[NSString class]])
      {
        NSString* cleaned =
            [(NSString*)c stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        NSData* decoded = [[NSData alloc] initWithBase64EncodedString:cleaned options:0];
        if (decoded.length > 0)
          return decoded;
      }
    }
    return nil;
  }

  // 2. XML <ckc>...</ckc> or base64 text
  NSString* text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
  if (text)
  {
    NSString* trimmed = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSRange startR = [trimmed rangeOfString:@"<ckc>" options:NSCaseInsensitiveSearch];
    if (startR.location != NSNotFound)
    {
      NSUInteger bodyStart = NSMaxRange(startR);
      NSRange endR = [trimmed rangeOfString:@"</ckc>"
                                    options:NSCaseInsensitiveSearch
                                      range:NSMakeRange(bodyStart, trimmed.length - bodyStart)];
      if (endR.location != NSNotFound)
      {
        NSString* inner = [[trimmed substringWithRange:NSMakeRange(bodyStart, endR.location - bodyStart)]
            stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        NSData* decoded = [[NSData alloc] initWithBase64EncodedString:inner options:0];
        if (decoded.length > 0)
          return decoded;
      }
    }
    if (![trimmed hasPrefix:@"{"] && ![trimmed hasPrefix:@"<"])
    {
      NSData* decoded = [[NSData alloc] initWithBase64EncodedString:trimmed options:0];
      if (decoded.length > 0)
        return decoded;
    }
    if ([trimmed hasPrefix:@"{"] || [trimmed hasPrefix:@"<"])
      return nil;
  }

  // 3. Raw binary CKC
  return data;
}

- (void)requestCKCWithSPC:(NSData*)spcData
                      skd:(NSString*)skd
               keyRequest:(AVContentKeyRequest*)keyRequest
{
  NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:self.licenseURL];
  req.HTTPMethod = @"POST";
  req.timeoutInterval = 20.0;

  for (NSString* key in self.headers)
    [req setValue:self.headers[key] forHTTPHeaderField:key];

  if (self.licenseBodyTemplate.length > 0)
  {
    NSString* spcB64 = [spcData base64EncodedStringWithOptions:0];
    NSMutableCharacterSet* allowed = [NSMutableCharacterSet alphanumericCharacterSet];
    [allowed addCharactersInString:@"-._~"];
    NSString* encodedSpc =
        [spcB64 stringByAddingPercentEncodingWithAllowedCharacters:allowed] ?: spcB64;

    NSString* bodyStr = [self.licenseBodyTemplate stringByReplacingOccurrencesOfString:@"{SPC_B64_URL}"
                                                                            withString:encodedSpc];
    bodyStr = [bodyStr stringByReplacingOccurrencesOfString:@"{SPC_B64}" withString:spcB64];
    req.HTTPBody = [bodyStr dataUsingEncoding:NSUTF8StringEncoding];

    if (self.licenseContentType.length > 0)
      [req setValue:self.licenseContentType forHTTPHeaderField:@"Content-Type"];
    else if (![req valueForHTTPHeaderField:@"Content-Type"])
      [req setValue:@"application/x-www-form-urlencoded" forHTTPHeaderField:@"Content-Type"];
  }
  else
  {
    req.HTTPBody = spcData;
    if (self.licenseContentType.length > 0)
      [req setValue:self.licenseContentType forHTTPHeaderField:@"Content-Type"];
    else if (![req valueForHTTPHeaderField:@"Content-Type"])
      [req setValue:@"application/octet-stream" forHTTPHeaderField:@"Content-Type"];
  }

  __weak KodiAVFairPlayDelegate* weakSelf = self;
  [[NSURLSession.sharedSession
      dataTaskWithRequest:req
        completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
          KodiAVFairPlayDelegate* strongSelf = weakSelf;
          if (!strongSelf)
            return;

          if (error)
          {
            CLog::Log(LOGERROR, "CAVFoundationPlayer: License HTTP error: {}",
                      error.localizedDescription.UTF8String);
            [keyRequest processContentKeyResponseError:error];
            return;
          }

          NSHTTPURLResponse* http = (NSHTTPURLResponse*)response;
          if (http && (http.statusCode < 200 || http.statusCode >= 300))
          {
            NSString* raw = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : @"";
            CLog::Log(LOGERROR, "CAVFoundationPlayer: License HTTP {}: {}",
                      static_cast<long>(http.statusCode),
                      raw ? std::string(raw.UTF8String).substr(0, 300) : "");
            NSError* httpErr =
                [NSError errorWithDomain:@"KodiFairPlay"
                                    code:http.statusCode
                                userInfo:@{
                                  NSLocalizedDescriptionKey : [NSString
                                      stringWithFormat:@"License HTTP %ld", (long)http.statusCode]
                                }];
            [keyRequest processContentKeyResponseError:httpErr];
            return;
          }

          NSData* ckcData = [strongSelf extractCKCFromData:data];
          if (!ckcData || ckcData.length == 0)
          {
            NSString* raw = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : @"";
            CLog::Log(LOGERROR, "CAVFoundationPlayer: Invalid CKC response: {}",
                      raw ? std::string(raw.UTF8String).substr(0, 300) : "");
            NSError* parseErr = [NSError errorWithDomain:@"KodiFairPlay"
                                                    code:3
                                                userInfo:@{
                                                  NSLocalizedDescriptionKey : @"Invalid CKC response"
                                                }];
            [keyRequest processContentKeyResponseError:parseErr];
            return;
          }

          AVContentKeyResponse* keyResp =
              [AVContentKeyResponse contentKeyResponseWithFairPlayStreamingKeyResponseData:ckcData];
          [keyRequest processContentKeyResponse:keyResp];
          CLog::Log(LOGINFO, "CAVFoundationPlayer: FairPlay license granted (CKC {} bytes)",
                    static_cast<unsigned long>(ckcData.length));
        }] resume];
}

@end

// -----------------------------------------------------------------------------
// AVPlayerItem / Notification Observer Bridge
// -----------------------------------------------------------------------------

@interface KodiAVPlayerObserver : NSObject
@property(nonatomic, assign) CAVFoundationPlayer* owner;
@end

@implementation KodiAVPlayerObserver

- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id>*)change
                       context:(void*)context
{
  CAVFoundationPlayer* owner = self.owner;
  if (!owner || ![object isKindOfClass:[AVPlayerItem class]])
    return;

  AVPlayerItem* item = (AVPlayerItem*)object;
  if ([keyPath isEqualToString:@"status"])
  {
    if (item.status == AVPlayerItemStatusReadyToPlay)
    {
      double dur = CMTIME_IS_NUMERIC(item.duration) ? CMTimeGetSeconds(item.duration) : 0.0;
      if (!std::isfinite(dur) || dur < 0.0)
        dur = 0.0;
      CGSize sz = item.presentationSize;
      owner->OnReadyToPlay(dur, static_cast<int>(sz.width), static_cast<int>(sz.height));
    }
    else if (item.status == AVPlayerItemStatusFailed)
    {
      std::string errMsg = item.error ? item.error.localizedDescription.UTF8String : "Unknown AVPlayerItem error";
      owner->OnPlaybackFailed(errMsg);
    }
  }
  else if ([keyPath isEqualToString:@"presentationSize"])
  {
    CGSize sz = item.presentationSize;
    if (sz.width > 0 && sz.height > 0)
    {
      double dur = CMTIME_IS_NUMERIC(item.duration) ? CMTimeGetSeconds(item.duration) : 0.0;
      if (!std::isfinite(dur) || dur < 0.0)
        dur = 0.0;
      owner->OnReadyToPlay(dur, static_cast<int>(sz.width), static_cast<int>(sz.height));
    }
  }
}

- (void)itemDidPlayToEnd:(NSNotification*)note
{
  if (self.owner)
    self.owner->OnPlaybackEnded();
}

- (void)itemFailedToPlayToEnd:(NSNotification*)note
{
  if (!self.owner)
    return;
  NSError* err = note.userInfo[AVPlayerItemFailedToPlayToEndTimeErrorKey];
  std::string msg = err ? err.localizedDescription.UTF8String : "Playback failed to reach end";
  self.owner->OnPlaybackFailed(msg);
}

@end

// -----------------------------------------------------------------------------
// CAVFoundationPlayer PIMPL
// -----------------------------------------------------------------------------

struct CAVFoundationPlayer::Impl
{
  AVURLAsset* asset{nil};
  AVPlayerItem* playerItem{nil};
  AVPlayer* player{nil};
  AVPlayerLayer* playerLayer{nil};
  AVContentKeySession* keySession{nil};
  KodiAVFairPlayDelegate* keyDelegate{nil};
  KodiAVPlayerObserver* observer{nil};
  id timeObserverToken{nil};
  dispatch_queue_t keyQueue{nil};
  bool kvoAttached{false};
};

// -----------------------------------------------------------------------------
// CAVFoundationPlayer Implementation
// -----------------------------------------------------------------------------

CAVFoundationPlayer::CAVFoundationPlayer(IPlayerCallback& callback)
  : IPlayer(callback), m_impl(std::make_unique<Impl>())
{
  m_name = "AVFoundationPlayer";
  m_type = "avfoundation";
}

CAVFoundationPlayer::~CAVFoundationPlayer()
{
  CloseFile(false);
}

bool CAVFoundationPlayer::Initialize(tinyxml2::XMLElement* pConfig)
{
  return true;
}

bool CAVFoundationPlayer::OpenFile(const CFileItem& file, const CPlayerOptions& options)
{
  CloseFile(false);

  std::unique_lock<CCriticalSection> lock(m_section);
  m_item = file;
  m_startPercent =
      (options.startpercent > 0.0 && options.startpercent < 100.0) ? options.startpercent : 0.0;
  m_startTimeSec = (m_startPercent == 0.0 && options.starttime > 0.0) ? options.starttime : 0.0;
  m_currentTimeSec = m_startTimeSec;
  m_durationSec = 0.0;
  m_speed = 1.0f;
  m_tempo = 1.0f;
  m_isPaused = false;
  m_isCaching = true;
  m_startedNotified = false;
  m_ended = false;
  m_failed = false;
  m_lastUnderlayValid = false;
  m_videoWidth = 0;
  m_videoHeight = 0;
  m_subtitleVisible = false;
  m_selectedSubtitle = -1;

  std::string urlStr = file.GetDynPath();
  if (urlStr.empty())
    urlStr = file.GetPath();

  if (urlStr.empty())
  {
    CLog::Log(LOGERROR, "CAVFoundationPlayer::OpenFile - empty URL");
    return false;
  }

  std::string drmMode = file.GetProperty("avfoundation.drm_mode").asString();
  StringUtils::ToLower(drmMode);
  std::string licenseUrlStr = file.GetProperty("avfoundation.license_url").asString();
  std::string certB64Str = file.GetProperty("avfoundation.cert_b64").asString();
  std::string certUrlStr = file.GetProperty("avfoundation.cert_url").asString();
  std::string licenseBodyTemplate = file.GetProperty("avfoundation.license_body_template").asString();
  std::string licenseContentType = file.GetProperty("avfoundation.license_content_type").asString();
  std::string licenseJsonPath = file.GetProperty("avfoundation.license_json_path").asString();
  std::string cidMode = file.GetProperty("avfoundation.cid_mode").asString();
  StringUtils::ToLower(cidMode);
  if (cidMode.empty())
    cidMode = "stripped";

  NSDictionary<NSString*, NSString*>* assetHeaders =
      ParseHeadersJSON(file.GetProperty("avfoundation.headers").asString());
  NSDictionary<NSString*, NSString*>* licenseHeaders =
      ParseHeadersJSON(file.GetProperty("avfoundation.license_headers").asString());
  if (licenseHeaders.count == 0)
    licenseHeaders = assetHeaders;

  NSData* certData = nil;
  bool wantsFairPlay = (drmMode != "none") && !licenseUrlStr.empty() &&
                       (!certB64Str.empty() || !certUrlStr.empty());

  if (wantsFairPlay)
  {
    if (!certB64Str.empty())
    {
      NSString* b64 = [NSString stringWithUTF8String:certB64Str.c_str()];
      certData = [[NSData alloc] initWithBase64EncodedString:b64 options:0];
    }
    else if (!certUrlStr.empty())
    {
      NSString* cu = [NSString stringWithUTF8String:certUrlStr.c_str()];
      certData = FetchCertificateSync(cu, licenseHeaders);
    }

    if (!certData || certData.length == 0)
    {
      CLog::Log(LOGERROR, "CAVFoundationPlayer::OpenFile - FairPlay certificate unavailable");
      return false;
    }
  }

  NSURL* mediaURL = nil;
  NSString* nsUrl = [NSString stringWithUTF8String:urlStr.c_str()];
  if ([nsUrl hasPrefix:@"http://"] || [nsUrl hasPrefix:@"https://"])
    mediaURL = [NSURL URLWithString:nsUrl];
  else
    mediaURL = [NSURL fileURLWithPath:nsUrl];

  if (!mediaURL)
  {
    CLog::Log(LOGERROR, "CAVFoundationPlayer::OpenFile - invalid URL");
    return false;
  }

  CLog::Log(LOGINFO, "CAVFoundationPlayer::OpenFile - Opening stream (drm={})",
            wantsFairPlay ? "fairplay" : "none");

  // Release lock before dispatching UI/AVFoundation setup on main thread
  lock.unlock();

  __block bool setupOk = false;
  CAVFoundationPlayer* selfPtr = this;

  RunOnMainSync(^{
    NSDictionary* assetOpts =
        assetHeaders.count > 0 ? @{@"AVURLAssetHTTPHeaderFieldsKey" : assetHeaders} : nil;
    AVURLAsset* asset = [AVURLAsset URLAssetWithURL:mediaURL options:assetOpts];

    if (wantsFairPlay)
    {
      NSURL* licURL = [NSURL URLWithString:[NSString stringWithUTF8String:licenseUrlStr.c_str()]];
      if (!licURL)
      {
        CLog::Log(LOGERROR, "CAVFoundationPlayer::OpenFile - invalid license URL");
        return;
      }
      AVContentKeySession* keySession =
          [AVContentKeySession contentKeySessionWithKeySystem:AVContentKeySystemFairPlayStreaming];
      KodiAVFairPlayDelegate* delegate = [[KodiAVFairPlayDelegate alloc] init];
      delegate.certData = certData;
      delegate.licenseURL = licURL;
      delegate.headers = licenseHeaders;
      delegate.licenseBodyTemplate =
          [NSString stringWithUTF8String:licenseBodyTemplate.c_str()];
      delegate.licenseContentType =
          [NSString stringWithUTF8String:licenseContentType.c_str()];
      delegate.licenseJsonPath = [NSString stringWithUTF8String:licenseJsonPath.c_str()];
      delegate.cidMode = [NSString stringWithUTF8String:cidMode.c_str()];

      dispatch_queue_t q = dispatch_queue_create("org.xbmc.kodi.avfoundation.keys", DISPATCH_QUEUE_SERIAL);
      [keySession setDelegate:delegate queue:q];
      [keySession addContentKeyRecipient:asset];

      m_impl->keySession = keySession;
      m_impl->keyDelegate = delegate;
      m_impl->keyQueue = q;
      CLog::Log(LOGINFO, "CAVFoundationPlayer: Attached official AVContentKeySession (FairPlay)");
    }

    AVPlayerItem* item = [AVPlayerItem playerItemWithAsset:asset];
    item.audioTimePitchAlgorithm = AVAudioTimePitchAlgorithmSpectral;

    AVPlayer* player = [AVPlayer playerWithPlayerItem:item];
    player.volume = m_volume;
    player.muted = m_muted;

    AVPlayerLayer* layer = [AVPlayerLayer playerLayerWithPlayer:player];
    layer.videoGravity = AVLayerVideoGravityResizeAspect;
    layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);

    KodiAVPlayerObserver* obs = [[KodiAVPlayerObserver alloc] init];
    obs.owner = selfPtr;
    [item addObserver:obs
           forKeyPath:@"status"
              options:NSKeyValueObservingOptionNew
              context:nullptr];
    [item addObserver:obs
           forKeyPath:@"presentationSize"
              options:NSKeyValueObservingOptionNew
              context:nullptr];

    [NSNotificationCenter.defaultCenter addObserver:obs
                                           selector:@selector(itemDidPlayToEnd:)
                                               name:AVPlayerItemDidPlayToEndTimeNotification
                                             object:item];
    [NSNotificationCenter.defaultCenter addObserver:obs
                                           selector:@selector(itemFailedToPlayToEnd:)
                                               name:AVPlayerItemFailedToPlayToEndTimeNotification
                                             object:item];

    id token = [player addPeriodicTimeObserverForInterval:CMTimeMakeWithSeconds(0.25, NSEC_PER_SEC)
                                                    queue:dispatch_get_main_queue()
                                               usingBlock:^(CMTime time) {
                                                 if (!selfPtr->m_isPlaying)
                                                   return;
                                                 double cur = CMTIME_IS_NUMERIC(time) ? CMTimeGetSeconds(time) : 0.0;
                                                 double dur = CMTIME_IS_NUMERIC(item.duration)
                                                                  ? CMTimeGetSeconds(item.duration)
                                                                  : 0.0;
                                                 if (!std::isfinite(cur) || cur < 0.0)
                                                   cur = 0.0;
                                                 if (!std::isfinite(dur) || dur < 0.0)
                                                   dur = 0.0;
                                                 bool buffering = (player.timeControlStatus ==
                                                                   AVPlayerTimeControlStatusWaitingToPlayAtSpecifiedRate);
                                                 selfPtr->OnTimeUpdate(cur, dur, buffering);
                                               }];

    m_impl->asset = asset;
    m_impl->playerItem = item;
    m_impl->player = player;
    m_impl->playerLayer = layer;
    m_impl->observer = obs;
    m_impl->timeObserverToken = token;
    m_impl->kvoAttached = true;

    auto* winSystem = dynamic_cast<CWinSystemOSX*>(CServiceBroker::GetWinSystem());
    if (winSystem)
    {
      winSystem->AttachVideoUnderlayLayer((__bridge void*)layer);
    }
    else
    {
      CLog::Log(LOGWARNING, "CAVFoundationPlayer: CWinSystemOSX unavailable");
    }

    [player play];
    setupOk = true;
  });

  if (!setupOk)
    return false;

  m_fileOpen = true;
  m_isPlaying = true;

  auto& cache = CServiceBroker::GetDataCacheCore();
  cache.Reset();
  cache.SetVideoDecoderName("AVFoundation (Hardware)", true);
  cache.SetAudioDecoderName("AVFoundation");
  cache.SetVideoRender(true);
  cache.SetGuiRender(true);
  cache.SetSpeed(1.0f, 1.0f);
  cache.SetPlayTimes(0, static_cast<int64_t>(m_startTimeSec * 1000.0), 0, 0);

  m_callback.OnPlayBackStarted(m_item);
  m_callback.OnAVStarted(m_item);
  m_startedNotified = true;

  return true;
}

bool CAVFoundationPlayer::CloseFile(bool reopen)
{
  bool wasOpen = m_fileOpen.exchange(false);
  m_isPlaying.store(false);
  bool endedNormally = m_ended.load();
  bool failed = m_failed.load();

  CBookmark bookmark;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    bookmark.timeInSeconds = endedNormally ? -1.0 : m_currentTimeSec;
    bookmark.totalTimeInSeconds = m_durationSec;
    bookmark.player = m_name;
    bookmark.type = CBookmark::RESUME;
    m_lastUnderlayValid = false;
  }

  RunOnMainSync(^{
    if (m_impl->player && m_impl->timeObserverToken)
    {
      [m_impl->player removeTimeObserver:m_impl->timeObserverToken];
      m_impl->timeObserverToken = nil;
    }

    if (m_impl->player)
      [m_impl->player pause];

    if (m_impl->observer)
    {
      m_impl->observer.owner = nullptr;
      [NSNotificationCenter.defaultCenter removeObserver:m_impl->observer];
      if (m_impl->kvoAttached && m_impl->playerItem)
      {
        [m_impl->playerItem removeObserver:m_impl->observer forKeyPath:@"status"];
        [m_impl->playerItem removeObserver:m_impl->observer forKeyPath:@"presentationSize"];
        m_impl->kvoAttached = false;
      }
      m_impl->observer = nil;
    }

    if (m_impl->keySession && m_impl->asset)
      [m_impl->keySession removeContentKeyRecipient:m_impl->asset];

    if (m_impl->playerLayer)
      m_impl->playerLayer.player = nil;

    auto* winSystem = dynamic_cast<CWinSystemOSX*>(CServiceBroker::GetWinSystem());
    if (winSystem)
      winSystem->DetachVideoUnderlayLayer();

    m_impl->playerLayer = nil;
    m_impl->player = nil;
    m_impl->playerItem = nil;
    m_impl->asset = nil;
    m_impl->keySession = nil;
    m_impl->keyDelegate = nil;
    m_impl->keyQueue = nil;
  });

  if (wasOpen)
  {
    if (endedNormally || (bookmark.totalTimeInSeconds > 0.0 && bookmark.timeInSeconds >= 0.0))
      m_callback.OnPlayerCloseFile(m_item, bookmark);

    CServiceBroker::GetDataCacheCore().Reset();

    if (!endedNormally && !failed && !reopen)
      m_callback.OnPlayBackStopped();
  }

  return true;
}

bool CAVFoundationPlayer::IsPlaying() const
{
  return m_isPlaying.load();
}

void CAVFoundationPlayer::Pause()
{
  if (!m_isPlaying)
    return;

  bool nowPaused = !m_isPaused.load();
  m_isPaused = nowPaused;

  float targetRate = nowPaused ? 0.0f : (m_speed * m_tempo);
  RunOnMainSync(^{
    if (m_impl->player)
    {
      if (nowPaused)
        [m_impl->player pause];
      else
        m_impl->player.rate = targetRate > 0.0f ? targetRate : 1.0f;
    }
  });

  CServiceBroker::GetDataCacheCore().SetSpeed(m_tempo, nowPaused ? 0.0f : m_speed);
  if (nowPaused)
    m_callback.OnPlayBackPaused();
  else
    m_callback.OnPlayBackResumed();
}

bool CAVFoundationPlayer::HasVideo() const
{
  return m_hasVideo.load();
}

bool CAVFoundationPlayer::HasAudio() const
{
  return m_hasAudio.load();
}

bool CAVFoundationPlayer::CanSeek() const
{
  std::unique_lock<CCriticalSection> lock(m_section);
  return m_durationSec > 0.0;
}

void CAVFoundationPlayer::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  int64_t deltaMs = (bLargeStep ? 30000 : 10000) * (bPlus ? 1 : -1);
  SeekTimeRelative(deltaMs);
}

void CAVFoundationPlayer::SeekPercentage(float fPercent)
{
  double dur = 0.0;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    dur = m_durationSec;
  }
  if (dur <= 0.0)
    return;
  float clamped = std::max(0.0f, std::min(100.0f, fPercent));
  SeekTime(static_cast<int64_t>((dur * static_cast<double>(clamped) / 100.0) * 1000.0));
}

void CAVFoundationPlayer::SeekTime(int64_t iTime)
{
  if (!m_isPlaying)
    return;

  double curBefore = 0.0;
  double dur = 0.0;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    curBefore = m_currentTimeSec;
    dur = m_durationSec;
  }

  double targetSec = std::max(0.0, static_cast<double>(iTime) / 1000.0);
  if (dur > 0.0)
    targetSec = std::min(targetSec, std::max(0.0, dur - 0.5));

  {
    std::unique_lock<CCriticalSection> lock(m_section);
    m_currentTimeSec = targetSec;
  }

  int64_t targetMs = static_cast<int64_t>(targetSec * 1000.0);
  int64_t offsetMs = targetMs - static_cast<int64_t>(curBefore * 1000.0);

  auto& cache = CServiceBroker::GetDataCacheCore();
  cache.SetStateSeeking(true);
  cache.SetPlayTimes(0, targetMs, 0, static_cast<int64_t>(dur * 1000.0));

  RunOnMainSync(^{
    if (m_impl->player)
    {
      CMTime cmTarget = CMTimeMakeWithSeconds(targetSec, 600);
      [m_impl->player seekToTime:cmTarget
                 toleranceBefore:kCMTimeZero
                  toleranceAfter:kCMTimeZero
               completionHandler:^(BOOL finished) {
                 CServiceBroker::GetDataCacheCore().SetStateSeeking(false);
                 CServiceBroker::GetDataCacheCore().SeekFinished(offsetMs);
               }];
    }
  });

  m_callback.OnPlayBackSeek(targetMs, offsetMs);
}

bool CAVFoundationPlayer::SeekTimeRelative(int64_t iTime)
{
  double cur = 0.0;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    cur = m_currentTimeSec;
  }
  SeekTime(static_cast<int64_t>(cur * 1000.0) + iTime);
  return true;
}

void CAVFoundationPlayer::SetSpeed(float speed)
{
  m_speed = speed;
  bool paused = (speed == 0.0f);
  m_isPaused = paused;
  float rate = paused ? 0.0f : (speed * m_tempo);

  RunOnMainSync(^{
    if (m_impl->player)
      m_impl->player.rate = rate;
  });

  CServiceBroker::GetDataCacheCore().SetSpeed(m_tempo, speed);
  m_callback.OnPlayBackSpeedChanged(static_cast<int>(speed));
}

void CAVFoundationPlayer::SetTempo(float tempo)
{
  m_tempo = std::max(0.5f, std::min(4.0f, tempo));
  if (!m_isPaused)
  {
    float rate = m_speed * m_tempo;
    RunOnMainSync(^{
      if (m_impl->player)
        m_impl->player.rate = rate;
    });
  }
  CServiceBroker::GetDataCacheCore().SetSpeed(m_tempo, m_isPaused ? 0.0f : m_speed);
}

void CAVFoundationPlayer::SetMute(bool bOnOff)
{
  m_muted = bOnOff;
  RunOnMainSync(^{
    if (m_impl->player)
      m_impl->player.muted = bOnOff;
  });
}

void CAVFoundationPlayer::SetVolume(float volume)
{
  m_volume = std::max(0.0f, std::min(1.0f, volume));
  RunOnMainSync(^{
    if (m_impl->player)
      m_impl->player.volume = m_volume;
  });
}

// -----------------------------------------------------------------------------
// Native Audio Track Selection (AVMediaCharacteristicAudible)
// -----------------------------------------------------------------------------

int CAVFoundationPlayer::GetAudioStreamCount() const
{
  if (!m_isPlaying)
    return 0;

  __block int count = 0;
  RunOnMainSync(^{
    if (m_impl->asset)
    {
      AVMediaSelectionGroup* group =
          [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicAudible];
      count = static_cast<int>(group.options.count);
    }
  });
  return count;
}

int CAVFoundationPlayer::GetAudioStream()
{
  if (!m_isPlaying)
    return -1;

  __block int idx = -1;
  RunOnMainSync(^{
    if (m_impl->asset && m_impl->playerItem)
    {
      AVMediaSelectionGroup* group =
          [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicAudible];
      AVMediaSelectionOption* cur = [m_impl->playerItem.currentMediaSelection
          selectedMediaOptionInMediaSelectionGroup:group];
      if (cur && group)
      {
        NSUInteger found = [group.options indexOfObject:cur];
        if (found != NSNotFound)
          idx = static_cast<int>(found);
      }
    }
  });
  return idx;
}

void CAVFoundationPlayer::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  info = AudioStreamInfo();
  if (!m_isPlaying)
    return;

  RunOnMainSync(^{
    if (!m_impl->asset)
      return;
    AVMediaSelectionGroup* group =
        [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicAudible];
    if (!group || group.options.count == 0)
      return;

    int targetIdx = index;
    if (targetIdx == CURRENT_STREAM && m_impl->playerItem)
    {
      AVMediaSelectionOption* cur = [m_impl->playerItem.currentMediaSelection
          selectedMediaOptionInMediaSelectionGroup:group];
      NSUInteger found = cur ? [group.options indexOfObject:cur] : 0;
      targetIdx = (found != NSNotFound) ? static_cast<int>(found) : 0;
    }

    if (targetIdx < 0 || targetIdx >= static_cast<int>(group.options.count))
      return;

    AVMediaSelectionOption* opt = group.options[targetIdx];
    info.valid = true;
    info.name = opt.displayName ? opt.displayName.UTF8String : "Audio";
    if (opt.extendedLanguageTag)
      info.language = KODI::LANGUAGE::CLanguageTag::Parse(opt.extendedLanguageTag.UTF8String);
    else if (opt.locale.languageCode)
      info.language = KODI::LANGUAGE::CLanguageTag::Parse(opt.locale.languageCode.UTF8String);
    info.codecName = "AVFoundation";
    info.channels = 2;
    info.samplerate = 48000;
  });
}

void CAVFoundationPlayer::SetAudioStream(int iStream)
{
  if (!m_isPlaying || iStream < 0)
    return;

  RunOnMainSync(^{
    if (!m_impl->asset || !m_impl->playerItem)
      return;
    AVMediaSelectionGroup* group =
        [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicAudible];
    if (group && iStream < static_cast<int>(group.options.count))
    {
      AVMediaSelectionOption* opt = group.options[iStream];
      [m_impl->playerItem selectMediaOption:opt inMediaSelectionGroup:group];
      CLog::Log(LOGINFO, "CAVFoundationPlayer: Selected audio track {}: {}", iStream,
                opt.displayName ? opt.displayName.UTF8String : "");
    }
  });
  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  m_callback.OnAVChange();
}

// -----------------------------------------------------------------------------
// Native Subtitle Track Selection (AVMediaCharacteristicLegible)
// -----------------------------------------------------------------------------

int CAVFoundationPlayer::GetSubtitleCount() const
{
  if (!m_isPlaying)
    return 0;

  __block int count = 0;
  RunOnMainSync(^{
    if (m_impl->asset)
    {
      AVMediaSelectionGroup* group =
          [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible];
      count = static_cast<int>(group.options.count);
    }
  });
  return count;
}

int CAVFoundationPlayer::GetSubtitle()
{
  if (!m_isPlaying)
    return -1;

  __block int idx = -1;
  RunOnMainSync(^{
    if (m_impl->asset && m_impl->playerItem)
    {
      AVMediaSelectionGroup* group =
          [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible];
      AVMediaSelectionOption* cur = [m_impl->playerItem.currentMediaSelection
          selectedMediaOptionInMediaSelectionGroup:group];
      if (cur && group)
      {
        NSUInteger found = [group.options indexOfObject:cur];
        if (found != NSNotFound)
          idx = static_cast<int>(found);
      }
    }
  });
  if (idx >= 0)
    m_selectedSubtitle = idx;
  return idx >= 0 ? idx : m_selectedSubtitle;
}

void CAVFoundationPlayer::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  info = SubtitleStreamInfo();
  if (!m_isPlaying)
    return;

  RunOnMainSync(^{
    if (!m_impl->asset)
      return;
    AVMediaSelectionGroup* group =
        [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible];
    if (!group || group.options.count == 0)
      return;

    int targetIdx = index;
    if (targetIdx == CURRENT_STREAM && m_impl->playerItem)
    {
      AVMediaSelectionOption* cur = [m_impl->playerItem.currentMediaSelection
          selectedMediaOptionInMediaSelectionGroup:group];
      NSUInteger found = cur ? [group.options indexOfObject:cur] : NSNotFound;
      if (found == NSNotFound)
        return;
      targetIdx = static_cast<int>(found);
    }

    if (targetIdx < 0 || targetIdx >= static_cast<int>(group.options.count))
      return;

    AVMediaSelectionOption* opt = group.options[targetIdx];
    info.valid = true;
    info.name = opt.displayName ? opt.displayName.UTF8String : "Subtitles";
    if (opt.extendedLanguageTag)
      info.language = KODI::LANGUAGE::CLanguageTag::Parse(opt.extendedLanguageTag.UTF8String);
    else if (opt.locale.languageCode)
      info.language = KODI::LANGUAGE::CLanguageTag::Parse(opt.locale.languageCode.UTF8String);
    info.codecName = "AVFoundation";
    if ([opt hasMediaCharacteristic:AVMediaCharacteristicContainsOnlyForcedSubtitles])
      info.flags = StreamFlags::FLAG_FORCED;
  });
}

void CAVFoundationPlayer::SetSubtitle(int iStream)
{
  if (!m_isPlaying)
    return;

  m_selectedSubtitle = iStream;
  m_subtitleVisible = (iStream >= 0);

  RunOnMainSync(^{
    if (!m_impl->asset || !m_impl->playerItem)
      return;
    AVMediaSelectionGroup* group =
        [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible];
    if (!group)
      return;
    if (iStream >= 0 && iStream < static_cast<int>(group.options.count))
    {
      AVMediaSelectionOption* opt = group.options[iStream];
      [m_impl->playerItem selectMediaOption:opt inMediaSelectionGroup:group];
      CLog::Log(LOGINFO, "CAVFoundationPlayer: Selected subtitle {}: {}", iStream,
                opt.displayName ? opt.displayName.UTF8String : "");
    }
    else
    {
      [m_impl->playerItem selectMediaOption:nil inMediaSelectionGroup:group];
    }
  });
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
  m_callback.OnAVChange();
}

bool CAVFoundationPlayer::GetSubtitleVisible() const
{
  return m_subtitleVisible;
}

void CAVFoundationPlayer::SetSubtitleVisible(bool bVisible)
{
  m_subtitleVisible = bVisible;
  if (!m_isPlaying)
    return;

  RunOnMainSync(^{
    if (!m_impl->asset || !m_impl->playerItem)
      return;
    AVMediaSelectionGroup* group =
        [m_impl->asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible];
    if (!group)
      return;
    if (!bVisible)
    {
      [m_impl->playerItem selectMediaOption:nil inMediaSelectionGroup:group];
    }
    else if (group.options.count > 0)
    {
      int idx = (m_selectedSubtitle >= 0 && m_selectedSubtitle < static_cast<int>(group.options.count))
                    ? m_selectedSubtitle
                    : 0;
      m_selectedSubtitle = idx;
      [m_impl->playerItem selectMediaOption:group.options[idx] inMediaSelectionGroup:group];
    }
  });
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
  m_callback.OnAVChange();
}

// -----------------------------------------------------------------------------
// Video Stream Info & Rendering
// -----------------------------------------------------------------------------

int CAVFoundationPlayer::GetVideoStreamCount() const
{
  return m_isPlaying ? 1 : 0;
}

int CAVFoundationPlayer::GetVideoStream() const
{
  return m_isPlaying ? 0 : -1;
}

void CAVFoundationPlayer::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  std::unique_lock<CCriticalSection> lock(m_section);
  info = VideoStreamInfo();
  if (!m_isPlaying)
    return;
  info.valid = true;
  info.width = m_videoWidth > 0 ? m_videoWidth : 1920;
  info.height = m_videoHeight > 0 ? m_videoHeight : 1080;
  info.videoAspectRatio = m_aspectRatio;
  info.codecName = "AVFoundation";
}

bool CAVFoundationPlayer::IsCaching() const
{
  return m_isCaching.load();
}

float CAVFoundationPlayer::GetCachePercentage() const
{
  return m_isCaching.load() ? 50.0f : 100.0f;
}

void CAVFoundationPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  auto* winSystem = dynamic_cast<CWinSystemOSX*>(CServiceBroker::GetWinSystem());
  if (!winSystem)
    return;

  auto& gfx = winSystem->GetGfxContext();
  if (clear)
    gfx.Clear(0);

  if (!m_isPlaying.load())
    return;

  bool effectiveFullScreen = gfx.IsFullScreenVideo();
  float normX = 0.0f;
  float normY = 0.0f;
  float normW = 1.0f;
  float normH = 1.0f;

  if (!effectiveFullScreen)
  {
    const CRect viewRect = gfx.GetViewWindow();
    const float gfxW = static_cast<float>(gfx.GetWidth());
    const float gfxH = static_cast<float>(gfx.GetHeight());
    if (gfxW > 0.0f && gfxH > 0.0f && viewRect.Width() > 0.0f && viewRect.Height() > 0.0f)
    {
      normX = viewRect.x1 / gfxW;
      normY = viewRect.y1 / gfxH;
      normW = viewRect.Width() / gfxW;
      normH = viewRect.Height() / gfxH;
    }
    else
    {
      effectiveFullScreen = true;
    }
  }

  bool changed = false;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    constexpr float kEps = 1e-4f;
    changed = !m_lastUnderlayValid || m_lastUnderlayFullScreen != effectiveFullScreen ||
              std::fabs(m_lastUnderlayX - normX) > kEps ||
              std::fabs(m_lastUnderlayY - normY) > kEps ||
              std::fabs(m_lastUnderlayW - normW) > kEps ||
              std::fabs(m_lastUnderlayH - normH) > kEps;
    if (changed)
    {
      m_lastUnderlayValid = true;
      m_lastUnderlayFullScreen = effectiveFullScreen;
      m_lastUnderlayX = normX;
      m_lastUnderlayY = normY;
      m_lastUnderlayW = normW;
      m_lastUnderlayH = normH;
    }
  }

  if (changed)
    winSystem->SetVideoUnderlayRect(effectiveFullScreen, normX, normY, normW, normH);
}

bool CAVFoundationPlayer::IsRenderingVideo() const
{
  return m_isPlaying.load();
}

float CAVFoundationPlayer::GetRenderAspectRatio() const
{
  std::unique_lock<CCriticalSection> lock(m_section);
  return m_aspectRatio;
}

// -----------------------------------------------------------------------------
// Observer Callbacks
// -----------------------------------------------------------------------------

void CAVFoundationPlayer::OnReadyToPlay(double durationSec, int width, int height)
{
  double startSeek = 0.0;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    if (durationSec > 0.0)
      m_durationSec = durationSec;
    if (width > 0 && height > 0)
    {
      m_videoWidth = width;
      m_videoHeight = height;
      m_aspectRatio = static_cast<float>(width) / static_cast<float>(height);
    }
    if (m_startPercent > 0.0 && m_durationSec > 0.0)
    {
      startSeek = m_durationSec * (m_startPercent / 100.0);
      m_startPercent = 0.0;
      m_startTimeSec = 0.0;
    }
    else if (m_startTimeSec > 0.0)
    {
      startSeek = m_startTimeSec;
      m_startTimeSec = 0.0;
    }
  }

  m_isCaching = false;
  auto& cache = CServiceBroker::GetDataCacheCore();
  if (width > 0 && height > 0)
  {
    cache.SetVideoDimensions(width, height);
    cache.SetVideoDAR(static_cast<float>(width) / static_cast<float>(height));
  }
  if (durationSec > 0.0)
    cache.SetPlayTimes(0, static_cast<int64_t>(m_currentTimeSec * 1000.0), 0,
                       static_cast<int64_t>(durationSec * 1000.0));
  cache.SignalVideoInfoChange();
  cache.SignalAudioInfoChange();
  cache.SignalSubtitleInfoChange();

  if (startSeek > 0.0)
    SeekTime(static_cast<int64_t>(startSeek * 1000.0));

  m_callback.OnAVChange();
  CLog::Log(LOGINFO, "CAVFoundationPlayer: Ready to play ({}x{}, duration {}s)", width, height,
            static_cast<int>(durationSec));
}

void CAVFoundationPlayer::OnTimeUpdate(double currentSec, double durationSec, bool buffering)
{
  double pendingStartSeek = 0.0;
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    m_currentTimeSec = currentSec;
    if (durationSec > 0.0)
    {
      m_durationSec = durationSec;
      if (m_startPercent > 0.0)
      {
        pendingStartSeek = m_durationSec * (m_startPercent / 100.0);
        m_startPercent = 0.0;
        m_startTimeSec = 0.0;
      }
    }
  }
  m_isCaching = buffering;
  CServiceBroker::GetDataCacheCore().SetPlayTimes(
      0, static_cast<int64_t>(currentSec * 1000.0), 0,
      static_cast<int64_t>(m_durationSec * 1000.0));

  if (pendingStartSeek > 0.0)
    SeekTime(static_cast<int64_t>(pendingStartSeek * 1000.0));
}

void CAVFoundationPlayer::OnPlaybackEnded()
{
  CLog::Log(LOGINFO, "CAVFoundationPlayer: Playback reached end");
  {
    std::unique_lock<CCriticalSection> lock(m_section);
    if (m_durationSec > 0.0)
      m_currentTimeSec = m_durationSec;
  }
  m_ended = true;
  m_isPlaying = false;
  m_callback.OnPlayBackEnded();
}

void CAVFoundationPlayer::OnPlaybackFailed(const std::string& reason)
{
  CLog::Log(LOGERROR, "CAVFoundationPlayer: Playback error: {}", reason);
  m_failed = true;
  m_isPlaying = false;
  m_callback.OnPlayBackError();
}
