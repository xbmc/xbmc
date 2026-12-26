/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebMediaReports.h"

#include <charconv>
#include <system_error>

using namespace KODI::WEB;

namespace
{
constexpr unsigned int MEDIA_PICTURES = 1;
constexpr unsigned int MEDIA_SOUND = 2;
constexpr unsigned int MEDIA_PLAYING = 4;

// Media events do not bubble: the document catches them on their way down to the element.
// HbbTV's polyfill gives media elements prototypes of its own, so the platform's getters read them.
constexpr const char* MEDIA_REPORT_SCRIPT = R"JS((function () {
  var handler = (window.webkit && window.webkit.messageHandlers &&
                 window.webkit.messageHandlers.kodimedia) || window.kodimedia;
  if (!handler)
    return;
  var frame = Math.random().toString(36).slice(2) + Math.random().toString(36).slice(2);
  var media = new Set();
  var last = 0;
  var getters = {};
  [[Element.prototype, ['localName']],
   [HTMLMediaElement.prototype, ['muted', 'volume', 'audioTracks', 'webkitAudioDecodedByteCount',
                                 'networkState', 'error', 'paused', 'ended']],
   [HTMLVideoElement.prototype, ['videoWidth']]].forEach(function (entry) {
    entry[1].forEach(function (name) {
      var descriptor = Object.getOwnPropertyDescriptor(entry[0], name);
      if (descriptor && descriptor.get)
        getters[name] = descriptor.get;
    });
  });
  function read(m, name) {
    return getters[name] ? getters[name].call(m) : undefined;
  }
  function sound(m) {
    if (read(m, 'muted') || read(m, 'volume') === 0)
      return false;
    var tracks = read(m, 'audioTracks');
    if (tracks)
      return tracks.length > 0;
    var decoded = read(m, 'webkitAudioDecodedByteCount');
    if (typeof decoded === 'number')
      return decoded > 0;
    return true;
  }
  function state(m) {
    if (read(m, 'networkState') === HTMLMediaElement.NETWORK_EMPTY || read(m, 'error'))
      return 0;
    return (read(m, 'localName') === 'video' && read(m, 'videoWidth') > 0 ? 1 : 0) |
           (sound(m) ? 2 : 0) | (!read(m, 'paused') && !read(m, 'ended') ? 4 : 0);
  }
  function update(event) {
    if (event.target instanceof HTMLMediaElement)
      media.add(event.target);
    var s = 0;
    media.forEach(function (m) { s |= state(m); });
    if (s === last)
      return;
    last = s;
    handler.postMessage(frame + ':' + s);
  }
  ['play', 'playing', 'pause', 'ended', 'emptied', 'error', 'loadedmetadata', 'loadeddata',
   'resize', 'volumechange'].forEach(function (type) {
    document.addEventListener(type, update, true);
  });
  window.addEventListener('pagehide', function () {
    if (last === 0)
      return;
    last = 0;
    handler.postMessage(frame + ':gone');
  }, true);
})();
)JS";
} // namespace

const std::string& KODI::WEB::MediaReportScript()
{
  static const std::string script = MEDIA_REPORT_SCRIPT;
  return script;
}

bool CWebMediaReports::Take(std::string_view report)
{
  const size_t colon = report.rfind(':');
  if (colon == std::string_view::npos || colon == 0)
    return false;

  const std::string_view frame = report.substr(0, colon);
  const std::string_view value = report.substr(colon + 1);
  unsigned int bits = 0;
  if (value != "gone")
  {
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), bits);
    if (error != std::errc() || end != value.data() + value.size() ||
        bits > (MEDIA_PICTURES | MEDIA_SOUND | MEDIA_PLAYING))
      return false;
  }

  const auto known = m_frames.find(frame);
  if (bits == 0 && known != m_frames.end())
    m_frames.erase(known);
  else if (bits != 0 && known != m_frames.end())
    known->second = bits;
  else if (bits != 0)
    m_frames.emplace(frame, bits);

  WebMediaState state;
  for (const auto& [name, frameBits] : m_frames)
  {
    state.video |= (frameBits & MEDIA_PICTURES) != 0;
    state.audio |= (frameBits & MEDIA_SOUND) != 0;
    state.playing |= (frameBits & MEDIA_PLAYING) != 0;
  }
  if (state == m_state)
    return false;

  m_state = state;
  return true;
}
