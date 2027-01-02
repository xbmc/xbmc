/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProcessInfoAndroid.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"

#include "platform/android/activity/AndroidTunnel.h"

using namespace VIDEOPLAYER;

CProcessInfo* CProcessInfoAndroid::Create()
{
  return new CProcessInfoAndroid();
}

void CProcessInfoAndroid::Register()
{
  CProcessInfo::RegisterProcessControl("android", CProcessInfoAndroid::Create);
}

EINTERLACEMETHOD CProcessInfoAndroid::GetFallbackDeintMethod()
{
  return EINTERLACEMETHOD::VS_INTERLACEMETHOD_DEINTERLACE_HALF;
}

bool CProcessInfoAndroid::WantsRawPassthrough()
{
  const std::string device = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE);

  if (std::string::npos != device.find("(RAW)"))
    return true;

  return false;
}

bool CProcessInfoAndroid::SupportsAudioTunneling(AVCodecID codecId)
{
  if (!CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoMediaCodecTunneling)
    return false;

  // HW A/V sync is only used by the AudioTrack sink in RAW mode, not with the IEC packer
  if (!WantsRawPassthrough())
    return false;

  // AC3 and E-AC3 are the formats tested with HW A/V sync (RAW is always 48 kHz)
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  if (codecId == AV_CODEC_ID_AC3)
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  else if (codecId == AV_CODEC_ID_EAC3)
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
  else
    return false;

  format.m_sampleRate = 48000;
  format.m_streamInfo.m_sampleRate = 48000;

  IAE* ae = CServiceBroker::GetActiveAE();
  return ae && ae->SupportsRaw(format);
}

bool CProcessInfoAndroid::TunnelOutputLost() const
{
  return CAndroidTunnel::IsOutputLost();
}

void CProcessInfoAndroid::ResetTunnelOutputLost()
{
  CAndroidTunnel::SetOutputLost(false);
}
