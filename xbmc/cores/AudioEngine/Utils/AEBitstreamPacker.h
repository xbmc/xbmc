/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEChannelInfo.h"
#include "AEPackIEC61937.h"

#include <list>
#include <stdint.h>
#include <vector>

class CAEStreamInfo;

class CAEBitstreamPacker
{
public:
  CAEBitstreamPacker();
  ~CAEBitstreamPacker();

  void Pack(CAEStreamInfo &info, uint8_t* data, int size);
  bool PackPause(CAEStreamInfo &info, unsigned int millis, bool iecBursts);
  //! Choose whether each complete burst is kept for PackLastBurst(). On by default. Turning it
  //! off also drops the burst kept so far.
  void SetRetainLastBurst(bool retain);

  //! Re-emit the last complete burst. Returns false when none is retained: retaining is off, or
  //! no burst has been packed since it was turned on. The retained burst is not byte-swapped, so
  //! the caller swaps it as it does a newly packed one.
  bool PackLastBurst();
  //! Start the next packet. A retained burst is kept: a packer lives as long as the sink it was
  //! opened for.
  void Reset();
  uint8_t* GetBuffer();
  unsigned int GetSize() const;
  static unsigned int GetOutputRate(const CAEStreamInfo& info);
  static CAEChannelInfo GetOutputChannelMap(const CAEStreamInfo& info);

private:
  void PackDTSHD(CAEStreamInfo &info, uint8_t* data, int size);
  void PackEAC3(CAEStreamInfo &info, uint8_t* data, int size);
  void RetainBurst();

  bool m_retainLastBurst = true;
  //! The last complete burst handed to the sink, kept apart from m_packedBuffer
  //! so re-emitting it cannot disturb an assembly in progress.
  std::vector<uint8_t> m_lastBurst;

  std::vector<uint8_t> m_eac3;
  unsigned int m_eac3Size = 0;
  unsigned int m_eac3FramesCount = 0;
  unsigned int m_eac3FramesPerBurst = 0;

  unsigned int  m_dataSize = 0;
  uint8_t       m_packedBuffer[MAX_IEC61937_PACKET];
  unsigned int m_pauseDuration = 0;
};

