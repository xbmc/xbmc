/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "web/WebTypes.h"

class IPlayerCallback;

namespace KODI::WEB
{

/*!
 * \brief What the media of the web player's view's page hold: video and audio, playing or paused.
 * From the start of a play, each change is reported to the player's callback as a change of the
 * page; the play itself stays a paused play without media for Kodi.
 */
class CWebPlayerMedia
{
public:
  //! \param callback the player's callback, called on the thread of the call that decides it
  explicit CWebPlayerMedia(IPlayerCallback& callback);

  //! No play: the page holds no media, the callback learns that the reports so far are the ended
  //! play's, and nothing is reported until Start().
  void Reset();

  //! The play started; media the page already holds are reported.
  void Start();

  //! The view's page reported what its media hold now.
  void Update(const WebMediaState& state);

  //! What was reported since Start(); no media before it and after Reset(). Playing only with media.
  WebMediaState GetReported() const;

private:
  void Report(const WebMediaState& state);

  IPlayerCallback& m_callback;
  CCriticalSection m_section;
  bool m_started{false};
  WebMediaState m_stored;
  //! a leaf: nothing is called while it is held
  mutable CCriticalSection m_reportedSection;
  WebMediaState m_reported;
};

} // namespace KODI::WEB
