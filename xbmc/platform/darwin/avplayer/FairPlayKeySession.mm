/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "FairPlayKeySession.h"

#include "utils/log.h"

#include <string>

namespace
{
std::string Describe(NSError* error)
{
  return error ? std::string(error.localizedDescription.UTF8String) : "unknown error";
}

NSError* MakeError(NSString* description)
{
  return [NSError errorWithDomain:@"tv.kodi.fairplay"
                             code:-1
                         userInfo:@{NSLocalizedDescriptionKey : description}];
}
} // namespace

@implementation KODIFairPlayKeySession
{
  AVContentKeySession* m_session;
  dispatch_queue_t m_queue;
  KODI::DARWIN::FairPlayConfig m_config;
}

- (instancetype)initWithConfig:(const KODI::DARWIN::FairPlayConfig&)config
{
  self = [super init];
  if (self)
  {
    m_config = config;
    m_queue = dispatch_queue_create("tv.kodi.fairplay", DISPATCH_QUEUE_SERIAL);
    m_session =
        [AVContentKeySession contentKeySessionWithKeySystem:AVContentKeySystemFairPlayStreaming];
    [m_session setDelegate:self queue:m_queue];
  }
  return self;
}

- (void)addAsset:(AVURLAsset*)asset
{
  [m_session addContentKeyRecipient:asset];
}

- (void)invalidate
{
  [m_session expire];
}

- (void)handleKeyRequest:(AVContentKeyRequest*)keyRequest
{
  NSString* identifier = nil;
  if ([keyRequest.identifier isKindOfClass:NSString.class])
    identifier = keyRequest.identifier;
  else if ([keyRequest.identifier isKindOfClass:NSURL.class])
    identifier = [keyRequest.identifier absoluteString];

  if (!identifier)
  {
    [keyRequest processContentKeyResponseError:MakeError(@"Key request without identifier")];
    return;
  }

  CLog::Log(LOGDEBUG, "KODIFairPlayKeySession: key request for {}", identifier.UTF8String);

  if (!m_config.LoadCertificate())
  {
    [keyRequest processContentKeyResponseError:MakeError(@"No application certificate")];
    return;
  }

  const std::string contentId = m_config.ContentId(identifier.UTF8String);
  NSData* certificate = [NSData dataWithBytes:m_config.certificate.data()
                                       length:m_config.certificate.size()];

  [keyRequest
      makeStreamingContentKeyRequestDataForApp:certificate
                             contentIdentifier:[NSData dataWithBytes:contentId.data()
                                                              length:contentId.size()]
                                       options:nil
                             completionHandler:^(NSData* spc, NSError* error) {
                               if (!spc)
                               {
                                 CLog::Log(LOGERROR,
                                           "KODIFairPlayKeySession: no key request data: {}",
                                           Describe(error));
                                 [keyRequest processContentKeyResponseError:error];
                                 return;
                               }

                               std::string ckc;
                               if (!self->m_config.RequestLicense(
                                       std::string(static_cast<const char*>(spc.bytes), spc.length),
                                       identifier.UTF8String, ckc))
                               {
                                 [keyRequest
                                     processContentKeyResponseError:MakeError(
                                                                        @"License request failed")];
                                 return;
                               }

                               NSData* response = [NSData dataWithBytes:ckc.data()
                                                                 length:ckc.size()];
                               [keyRequest
                                   processContentKeyResponse:
                                       [AVContentKeyResponse
                                           contentKeyResponseWithFairPlayStreamingKeyResponseData:
                                               response]];
                               CLog::Log(LOGINFO, "KODIFairPlayKeySession: key delivered");
                             }];
}

#pragma mark - AVContentKeySessionDelegate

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

- (void)contentKeySession:(AVContentKeySession*)session
        contentKeyRequest:(AVContentKeyRequest*)keyRequest
         didFailWithError:(NSError*)error
{
  CLog::Log(LOGERROR, "KODIFairPlayKeySession: key request failed: {} [{}] {}", Describe(error),
            [keyRequest.identifier description].UTF8String ?: "",
            error.description.UTF8String ?: "");
}

@end
