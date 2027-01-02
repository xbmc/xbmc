/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/IApplicationComponent.h"
#include "settings/lib/ISettingCallback.h"

#include <string>

class CApplication;
class CSetting;
class IMsgTargetCallback;
class IWindowManagerCallback;

/*!
 * \brief Class handling application support for skin management.
 */
class CApplicationSkinHandling : public IApplicationComponent, public ISettingCallback
{
  friend class CApplication;

public:
  CApplicationSkinHandling(IMsgTargetCallback* msgCb,
                           IWindowManagerCallback* wCb,
                           bool& bInitializing);

  void UnloadSkin();

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void ReloadSkin(bool confirm = false);

  /*!
   * \brief Reload the skin for a newly loaded profile, unless that has been done since it loaded.
   */
  void ReloadSkinForProfile();

  bool LoadSkin(const std::string& skinID);

protected:
  bool LoadCustomWindows();

  /*!
 * \brief Called by the application main/render thread for processing
 *        operations belonging to the skin.
 */
  void ProcessSkin() const;

  /*!
   * \brief Run a skin reload that was deferred out of a nested render loop.
   *
   * Does nothing unless a reload is pending and the render loop has unwound.
   */
  void ProcessPendingSkinReload();

  bool m_saveSkinOnUnloading = true;
  bool m_confirmSkinChange = true;
  bool m_ignoreSkinSettingChanges = false;
  bool m_pendingSkinReload = false;
  bool m_pendingSkinReloadConfirm = false;
  //! the skin was reloaded since the last profile load and the last add-on enabled after it
  bool m_reloadedSinceProfileLoad = false;
  IMsgTargetCallback* m_msgCb;
  IWindowManagerCallback* m_wCb;
  bool& m_bInitializing;
};
