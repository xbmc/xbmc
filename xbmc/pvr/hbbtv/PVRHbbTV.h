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
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CEvent;
class CFileItem;

namespace ADDON
{
class CAddon;
}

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

  //! Forget the applications and terminate a running one the channel started. Called when the AIT
  //! stream closes.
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

  //! HbbTV is enabled, no application is running and the playing channel signals an autostart
  //! application.
  bool CanLaunchAutostartApplication() const;

  //! Start the autostart application of the playing channel if there is one, HbbTV is enabled and
  //! no application is running.
  bool LaunchAutostartApplicationIfIdle();

  //! Start the autostart application off the calling thread, which never waits for the engine.
  static void QueueAutostartApplication();

  /*!
   * An application at the given URL without a broadcast, such as a web app's, for a view another
   * feature opens and closes, see RunApplication(). Closes the running application.
   */
  std::shared_ptr<CPVRGUIHbbTVApplication> CreateApplication(const std::string& url);

  /*!
   * The application of CreateApplication() runs in the view, as the running application, which no
   * channel closes.
   * \param end ends the view's owner, which closes the view, where the application is closed
   */
  void RunApplication(KODI::WEB::WebViewId view,
                      std::shared_ptr<CPVRGUIHbbTVApplication> application,
                      std::function<void()> end);

  void CloseApplication();
  bool IsApplicationRunning() const;

  //! The view of the running application, KODI::WEB::INVALID_WEB_VIEW without one.
  KODI::WEB::WebViewId GetApplicationView() const;

  //! The running application, nullptr without one.
  std::shared_ptr<CPVRGUIHbbTVApplication> GetApplication() const;

  //! Cookies, storage and cache of the applications of one broadcaster organisation.
  static std::string StorageProfile(uint32_t organisationId);

  //! The storage profile of a web app whose pages are HbbTV applications: that of its
  //! organisation's applications where its manifest names the organisation, else its own.
  static std::string WebAppStorageProfile(const ADDON::CAddon& webapp);

  /*!
   * The view setup of an application: that of the web app naming it, if one does, with the uplink
   * of the PVR settings where the web app names none.
   */
  static KODI::WEB::WebViewSetup ApplicationViewSetup(
      const std::optional<KODI::WEB::WebViewSetup>& webApp,
      const KODI::WEB::WebViewSetup& pvrSettings);

  //! Close the running application and discard the data of every broadcaster organisation's
  //! applications.
  void ClearStoredData();

private:
  bool IsEnabled() const;
  void TakeSection(const CAITSection& section, std::optional<unsigned int> channelTable);
  bool EndChannelTable();
  void CloseChannelApplication();
  void LoadChannelTable(const std::string& url, unsigned int channelTable);
  void Autostart();
  //! \param signalled the application as the AIT signals it, if it does
  bool Launch(const std::string& url, const std::optional<CPVRHbbTVApplication>& signalled);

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
  //! Ends the owner of the running application's view, for one that runs without the channel
  std::function<void()> m_endApplication;
  //! What the last application's documents reported, expected of the next one's
  std::vector<KODI::WEB::WebKeySystem> m_keySystems;
};

} // namespace PVR
