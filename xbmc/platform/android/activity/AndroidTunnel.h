/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cstdint>

/*!
 * \brief State shared by the MediaCodec video decoder and the AudioTrack sink
 * for tunneled playback (video rendered by the decoder, synchronized by the
 * platform to an AudioTrack opened with FLAG_HW_AV_SYNC on the same audio
 * session).
 *
 * The decoder owns the session: it publishes the audio session id while a
 * tunneled codec is configured and clears it on close. The sink binds its
 * AudioTrack to the published session and reports when audio is flowing.
 */
class CAndroidTunnel
{
public:
  //! Added to audio and video presentation times so they are never negative.
  static constexpr int64_t PTS_OFFSET_US = 10000000;

  static void SetSessionId(int sessionId) { SessionId().store(sessionId); }
  static int GetSessionId() { return SessionId().load(); }

  //! The sink reports the session its HW A/V sync track writes to. Attachment is tracked per
  //! session so a write that completes after the video moved to another session (or closed)
  //! does not count for the new one.
  static void SetAudioAttached(int sessionId) { AttachedSession().store(sessionId); }
  //! Clears the attachment only if it still belongs to \p sessionId.
  static void DetachAudio(int sessionId)
  {
    int expected = sessionId;
    AttachedSession().compare_exchange_strong(expected, 0);
  }
  static bool IsAudioAttached()
  {
    const int session = SessionId().load();
    return session > 0 && AttachedSession().load() == session;
  }

  //! Set when output held for a pause is discarded (track flushed or recreated, decoder
  //! reopened), so playback cannot simply go on from where it paused.
  static void SetOutputLost(bool lost) { OutputLost().store(lost); }
  static bool IsOutputLost() { return OutputLost().load(); }

private:
  static std::atomic<bool>& OutputLost()
  {
    static std::atomic<bool> lost{false};
    return lost;
  }
  static std::atomic<int>& SessionId()
  {
    static std::atomic<int> sessionId{0};
    return sessionId;
  }
  static std::atomic<int>& AttachedSession()
  {
    static std::atomic<int> attached{0};
    return attached;
  }
};
