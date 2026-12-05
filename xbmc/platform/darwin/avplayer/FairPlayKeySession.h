/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FairPlayConfig.h"

#import <AVFoundation/AVFoundation.h>

/*!
 * \brief Answers the FairPlay key requests of the assets added to it, using
 * the license server described by a FairPlayConfig.
 */
@interface KODIFairPlayKeySession : NSObject <AVContentKeySessionDelegate>

- (instancetype)initWithConfig:(const KODI::DARWIN::FairPlayConfig&)config;
- (void)addAsset:(AVURLAsset*)asset;
- (void)invalidate;

@end
