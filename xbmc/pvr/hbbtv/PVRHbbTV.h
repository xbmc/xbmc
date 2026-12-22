/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "pvr/IPVRComponent.h"
#include "pvr/hbbtv/PVRHbbTVApplication.h"
#include "threads/CriticalSection.h"
#include "web/WebTypes.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CEvent;
class CFileItem;

namespace PVR
{
struct CAITSection;
class CPVRGUIHbbTVApplication;

/*!
 * Interactive applications signalled for the channel currently being played. Fed by the
 * AIT stream of the playing channel, or by the XML AIT its PVR client names for it, and empty
 * whenever neither is in force.
 */
class CPVRHbbTV : public IPVRComponent
{
public:
  //! Take over the applications of one AIT section. A new table version replaces all sections.
  void OnSection(const CAITSection& section);

  //! Forget the applications and terminate a running one. Called when the AIT stream closes.
  void Clear();

  //! Playback of a new item started, its picture is not settled yet.
  void OnPlaybackStarted(const CFileItem& item);

  //! Playback of the item ended, and with it an application the channel started, whatever the
  //! source of its AIT, or one started by URL on a channel without any.
  void OnPlaybackStopped();

  //! Audio and video of the playing item are in sync.
  void OnAVStarted();

  //! Start the web engine ahead of the first application, if HbbTV is enabled; see
  //! KODI::WEB::IWebBackend::PrepareEngine() for \p cancel.
  void PrepareEngine(CEvent* cancel);

  bool HasApplications() const;
  std::vector<CPVRHbbTVApplication> GetApplications() const;

  //! The autostart application with the highest priority, if any.
  std::optional<CPVRHbbTVApplication> GetAutostartApplication() const;

  //! Start the application at the given URL in a view of its own. Returns false without a web
  //! backend.
  bool LaunchApplication(const std::string& url);

  //! Start the autostart application of the playing channel, if there is one.
  bool LaunchAutostartApplication();

  void CloseApplication();
  bool IsApplicationRunning() const;

  //! The view of the running application, KODI::WEB::INVALID_WEB_VIEW without one.
  KODI::WEB::WebViewId GetApplicationView() const;

  //! The running application, nullptr without one.
  std::shared_ptr<CPVRGUIHbbTVApplication> GetApplication() const;

  //! Cookies, storage and cache of the applications of one broadcaster organisation.
  static std::string StorageProfile(uint32_t organisationId);

  //! Close the running application and discard the data of every broadcaster organisation's
  //! applications.
  void ClearStoredData();

private:
  void TakeSection(const CAITSection& section, std::optional<unsigned int> channelTable);
  bool EndChannelTable();
  void LoadChannelTable(const std::string& url, unsigned int channelTable);
  void Autostart();
  bool Launch(const std::string& url, uint32_t organisationId);

  mutable CCriticalSection m_critSection;
  //! Counts the XML AITs of channels, so that one loaded for a channel no longer playing is dropped
  unsigned int m_channelTable{0};
  bool m_channelTableInForce{false};
  std::optional<uint8_t> m_version;
  bool m_autostartDone{false}; // once per channel, so a closed application stays closed
  bool m_avStarted{false};
  std::map<uint8_t, std::vector<CPVRHbbTVApplication>> m_sections;
  KODI::WEB::WebViewId m_view{KODI::WEB::INVALID_WEB_VIEW};
  std::shared_ptr<CPVRGUIHbbTVApplication> m_application;
  //! What the last application's documents reported, expected of the next one's
  std::vector<KODI::WEB::WebKeySystem> m_keySystems;
};

} // namespace PVR
