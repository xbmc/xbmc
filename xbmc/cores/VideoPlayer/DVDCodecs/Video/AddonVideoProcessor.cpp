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
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <string>
#include <utility>

using namespace ADDON;

std::vector<AddonInfoPtr> CAddonVideoProcessor::GetEnabled()
{
  std::vector<AddonInfoPtr> addons;
  CServiceBroker::GetAddonMgr().GetAddonInfos(addons, true, AddonType::VIDEOPROCESSOR);
  const std::string first = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR);
  std::ranges::stable_partition(addons, [&first](const AddonInfoPtr& addon)
                                { return addon->ID() == first; });
  return addons;
}

std::shared_ptr<CAddonVideoProcessor> CAddonVideoProcessor::Create(
    const VIDEO_PROCESSOR_STREAM& stream)
{
  auto processor = std::make_shared<CAddonVideoProcessor>(stream);
  for (const AddonInfoPtr& info : GetEnabled())
    processor->Open(info);
  return processor->m_instances.empty() ? nullptr : processor;
}

CAddonVideoProcessor::CAddonVideoProcessor(const VIDEO_PROCESSOR_STREAM& stream)
  : m_stream(stream),
    m_output{stream.decoded, 0},
    m_chain(stream.layout)
{
}

void CAddonVideoProcessor::Open(const AddonInfoPtr& info)
{
  VIDEO_PROCESSOR_STREAM stream = m_stream;
  stream.index = static_cast<unsigned int>(m_instances.size());
  stream.input = m_output.format;
  VIDEO_PROCESSOR_OUTPUT output = {m_output.format, 0};

  auto instance = std::make_unique<CInstance>(info);
  const bool opened = instance->Open(stream, output);
  CLog::LogF(LOGINFO, "{} {} {}x{} {} bit at {:.3f} fps, output {}x{} at {:.3f} fps", info->ID(),
             opened ? "processes" : "does not process", stream.input.width, stream.input.height,
             stream.bit_depth, stream.input.fps, output.format.width, output.format.height,
             output.format.fps);
  if (!opened)
    return;

  m_chain.Add(instance->Get(), stream.input, output.format);
  m_output = {output.format, std::max(m_output.prefetch, output.prefetch)};
  m_instances.emplace_back(std::move(instance));
}

void CAddonVideoProcessor::Reset()
{
  for (const auto& instance : m_instances)
    instance->Reset();
}

bool CAddonVideoProcessor::Decode(const VIDEO_PROCESSOR_PACKET& packet)
{
  bool wanted = true;
  for (const auto& instance : m_instances)
    wanted &= instance->Decode(packet);
  return wanted;
}

void CAddonVideoProcessor::Submit(const VIDEO_PROCESSOR_PICTURE& picture,
                                  const std::shared_ptr<const void>& source)
{
  for (const auto& instance : m_instances)
    instance->Submit(picture, source);
}

void CAddonVideoProcessor::ReleaseGraphics()
{
  m_chain.Clear();
  for (const auto& instance : m_instances)
    instance->ReleaseGraphics();
}

CAddonVideoProcessor::CInstance::CInstance(const AddonInfoPtr& addonInfo)
  : IAddonInstanceHandler(ADDON_INSTANCE_VIDEOPROCESSOR, addonInfo)
{
  m_ifc.videoprocessor = &m_instance;
}

CAddonVideoProcessor::CInstance::~CInstance()
{
  DestroyInstance();
}

bool CAddonVideoProcessor::CInstance::Open(const VIDEO_PROCESSOR_STREAM& stream,
                                           VIDEO_PROCESSOR_OUTPUT& output)
{
  if (CreateInstance() != ADDON_STATUS_OK || !m_toAddon.open(&m_instance, &stream, &output) ||
      output.format.width == 0 || output.format.height == 0)
    return false;

  if (stream.input.fps <= 0.0 || output.format.fps <= 0.0)
    output.format.fps = stream.input.fps;

  if (output.format.fps == stream.input.fps || stream.input.fps == stream.decoded.fps)
    return true;

  CLog::LogF(LOGWARNING, "{} cannot change the rate after another add-on", ID());
  return false;
}

double CAddonVideoProcessor::CInstance::GetDisplayFps(KODI_HANDLE instance,
                                                      const VIDEO_PROCESSOR_OUTPUT* output)
{
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  RESOLUTION res = gfx.GetVideoResolution();
  if (gfx.IsFullScreenRoot() &&
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF)
  {
    const VIDEO_PROCESSOR_FORMAT& format = output->format;
    res = CResolutionUtils::ChooseBestResolution(static_cast<float>(format.fps), format.width,
                                                 format.height,
                                                 format.stereo != VIDEO_PROCESSOR_STEREO_NONE);
  }
  // Not GetFPS(), which reads the mode in place, where the main thread can replace it
  const float fps = gfx.GetResInfo(res).fRefreshRate;
  return fps > 0.0f ? static_cast<double>(fps) : 60.0;
}

void CAddonVideoProcessor::CInstance::Submit(const VIDEO_PROCESSOR_PICTURE& picture,
                                             std::shared_ptr<const void> source)
{
  // The add-on can be done with it before this call returns
  {
    std::lock_guard lock(m_keptMutex);
    m_kept[picture.id] = std::move(source);
  }
  if (!m_toAddon.submit(&m_instance, &picture))
    ReleasePicture(this, picture.id);
}

void CAddonVideoProcessor::CInstance::ReleasePicture(KODI_HANDLE instance, uint64_t id)
{
  auto* self = static_cast<CInstance*>(instance);
  std::shared_ptr<const void> source; // released without the lock
  std::lock_guard lock(self->m_keptMutex);
  if (const auto kept = self->m_kept.find(id); kept != self->m_kept.end())
  {
    source = std::move(kept->second);
    self->m_kept.erase(kept);
  }
}
