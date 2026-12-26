/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonVideoProcessor.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

using namespace ADDON;

std::shared_ptr<CAddonVideoProcessor> CAddonVideoProcessor::Create(
    const VIDEO_PROCESSOR_STREAM& stream)
{
  const std::string id = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR);
  const AddonInfoPtr info =
      CServiceBroker::GetAddonMgr().GetAddonInfo(id, AddonType::VIDEOPROCESSOR);
  if (!info || CServiceBroker::GetAddonMgr().IsAddonDisabled(id))
    return nullptr;

  auto processor = std::make_shared<CAddonVideoProcessor>(info, stream);
  const bool opened = processor->Open();
  const VIDEO_PROCESSOR_OUTPUT& output = processor->GetOutput();
  CLog::LogF(LOGINFO, "{} {} {}x{} {} bit at {:.3f} fps, output {}x{} at {:.3f} fps", id,
             opened ? "processes" : "does not process", stream.width, stream.height,
             stream.bit_depth, stream.fps, output.width, output.height, output.fps);
  return opened ? processor : nullptr;
}

CAddonVideoProcessor::CAddonVideoProcessor(const AddonInfoPtr& addonInfo,
                                           const VIDEO_PROCESSOR_STREAM& stream)
  : IAddonInstanceHandler(ADDON_INSTANCE_VIDEOPROCESSOR, addonInfo),
    m_stream(stream),
    m_output{stream.width, stream.height, stream.fps, stream.color}
{
  m_ifc.videoprocessor = &m_instance;
}

CAddonVideoProcessor::~CAddonVideoProcessor()
{
  DestroyInstance();
}

bool CAddonVideoProcessor::Open()
{
  return CreateInstance() == ADDON_STATUS_OK && m_toAddon.open(&m_instance, &m_stream, &m_output) &&
         m_output.width > 0 && m_output.height > 0;
}

bool CAddonVideoProcessor::Render(const VIDEO_PROCESSOR_TEXTURES& current,
                                  const VIDEO_PROCESSOR_TEXTURES* next,
                                  double position,
                                  uintptr_t (&output)[3])
{
  return m_toAddon.render(&m_instance, &current, next, position, output) && output[0] &&
         output[1] && (output[2] || m_stream.layout != VIDEO_PROCESSOR_LAYOUT_PLANAR);
}
