/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Browser side of EmeBridge.h: key sessions of the browser's Encrypted Media Extensions.
// A binary add-on asks for a session and exchanges its messages with the licence server;
// mse_bridge.js gives the keys to the <video> element that plays the stream.

mergeInto(LibraryManager.library, {
  $Eme : {
    sessions : new Map(),
    nextHandle : 1,
    // Per key system: a promise of its MediaKeys and whether the browser offers it.
    systems : new Map(),
    // setMediaKeys() calls run one after the other; the promise of the last one.
    attaching : null,
    // In the order of WASM_EME_KEY_STATUS.
    KEY_STATUSES : [
      'usable', 'expired', 'released', 'output-restricted', 'output-downscaled',
      'usable-in-future', 'status-pending', 'internal-error'
    ],

    VIDEO_TYPES : [
      'video/mp4; codecs="avc1.42E01E"', 'video/mp4; codecs="avc1.640028"',
      'video/mp4; codecs="hev1.1.6.L93.B0"', 'video/mp4; codecs="hvc1.1.6.L93.B0"',
      'video/mp4; codecs="vp09.00.40.08"', 'video/mp4; codecs="av01.0.08M.08"'
    ],
    AUDIO_TYPES : [
      'audio/mp4; codecs="mp4a.40.2"', 'audio/mp4; codecs="ac-3"', 'audio/mp4; codecs="ec-3"',
      'audio/mp4; codecs="opus"', 'audio/mp4; codecs="flac"'
    ],

    system : function(name) {
      var system = Eme.systems.get(name);
      if (system)
        return system;
      system = {available : -1, keys : null};
      Eme.systems.set(name, system);
      if (typeof navigator.requestMediaKeySystemAccess !== 'function')
        system.keys = Promise.reject(new Error('no Encrypted Media Extensions'));
      else
      {
        var capabilities = function(types) {
          return types.map(function(type) { return {contentType : type}; });
        };
        system.keys = navigator
                          .requestMediaKeySystemAccess(name, [ {
                            initDataTypes : [ 'cenc', 'keyids' ],
                            videoCapabilities : capabilities(Eme.VIDEO_TYPES),
                            audioCapabilities : capabilities(Eme.AUDIO_TYPES)
                          } ])
                          .then(function(access) { return access.createMediaKeys(); });
      }
      system.keys.then(function() { system.available = 1; }, function(e) {
        system.available = 0;
        console.warn('[kodi][eme] ' + name + ': ' + e.message);
      });
      return system;
    },

    hex : function(bytes) {
      var text = '';
      for (var i = 0; i < bytes.length; i++)
        text += (bytes[i] < 16 ? '0' : '') + bytes[i].toString(16);
      return text;
    },

    bytes : function(source) {
      return ArrayBuffer.isView(source)
                 ? new Uint8Array(source.buffer, source.byteOffset, source.byteLength)
                 : new Uint8Array(source);
    },

    // PlayReady wraps its licence request in an XML document, as UTF-16.
    playReadyChallenge : function(message) {
      var text = new TextDecoder('utf-16le').decode(message);
      if (text.indexOf('PlayReadyKeyMessage') < 0)
        return message;
      var challenge = new DOMParser().parseFromString(text, 'application/xml')
                          .getElementsByTagName('Challenge')[0];
      if (!challenge)
        return message;
      var binary = atob(challenge.textContent);
      var bytes = new Uint8Array(binary.length);
      for (var i = 0; i < binary.length; i++)
        bytes[i] = binary.charCodeAt(i);
      return bytes;
    },

    // keys: null to take them off the element.
    attach : function(video, keys) {
      var done = (Eme.attaching || Promise.resolve()).then(function() {
        return video.setMediaKeys(keys);
      });
      Eme.attaching = done.catch(function() {});
      return done;
    },
  },

  eme_probe_key_system__deps : [ '$Eme' ],
  eme_probe_key_system__proxy : 'sync',
  eme_probe_key_system : function(keySystemPtr) {
    return Eme.system(UTF8ToString(keySystemPtr)).available;
  },

  eme_set_server_certificate__deps : [ '$Eme' ],
  eme_set_server_certificate__proxy : 'sync',
  eme_set_server_certificate : function(keySystemPtr, dataPtr, size) {
    var name = UTF8ToString(keySystemPtr);
    var certificate = HEAPU8.slice(dataPtr, dataPtr + size);
    var system = Eme.system(name);
    system.keys = system.keys.then(function(keys) {
      return keys.setServerCertificate(certificate).then(function() { return keys; });
    });
    system.keys.catch(function(e) {
      console.error('[kodi][eme] ' + name + ' server certificate: ' + e.message);
    });
  },

  eme_create_session__deps : [ '$Eme' ],
  eme_create_session__proxy : 'sync',
  eme_create_session : function(keySystemPtr, typePtr, dataPtr, size) {
    var name = UTF8ToString(keySystemPtr);
    var type = UTF8ToString(typePtr);
    var initData = HEAPU8.slice(dataPtr, dataPtr + size);
    var handle = Eme.nextHandle++;
    var entry = {keys : null, session : null, messages : [], statuses : new Map(), failed : false};
    Eme.sessions.set(handle, entry);
    Eme.system(name)
        .keys
        .then(function(keys) {
          if (Eme.sessions.get(handle) !== entry)
            return;
          var session = keys.createSession();
          entry.keys = keys;
          entry.session = session;
          session.addEventListener('message', function(event) {
            var message = new Uint8Array(event.message);
            entry.messages.push(name === 'com.microsoft.playready' ? Eme.playReadyChallenge(message)
                                                                   : message);
          });
          session.addEventListener('keystatuseschange', function() {
            entry.statuses.clear();
            session.keyStatuses.forEach(function(status, keyId) {
              entry.statuses.set(Eme.hex(Eme.bytes(keyId)), status);
            });
            console.log('[kodi][eme] session ' + handle + ' keys: ' +
                        Array.from(entry.statuses, function(e) { return e.join(' '); }).join(', '));
          });
          return session.generateRequest(type, initData);
        })
        .catch(function(e) {
          console.error('[kodi][eme] ' + name + ' session: ' + e.message);
          entry.failed = true;
        });
    return handle;
  },

  eme_read_message__deps : [ '$Eme' ],
  eme_read_message__proxy : 'sync',
  eme_read_message : function(handle, bufferPtr, capacity) {
    var entry = Eme.sessions.get(handle);
    if (!entry || entry.failed)
      return -1;
    if (entry.messages.length === 0)
      return 0;
    var message = entry.messages[0];
    if (message.length <= capacity)
    {
      HEAPU8.set(message, bufferPtr);
      entry.messages.shift();
    }
    return message.length;
  },

  eme_update__deps : [ '$Eme' ],
  eme_update__proxy : 'sync',
  eme_update : function(handle, dataPtr, size) {
    var entry = Eme.sessions.get(handle);
    if (!entry || !entry.session || entry.failed)
      return -1;
    entry.session.update(HEAPU8.slice(dataPtr, dataPtr + size)).catch(function(e) {
      console.error('[kodi][eme] licence refused: ' + e.message);
      // A refused renewal leaves the session as it is.
      if (entry.statuses.size === 0)
        entry.failed = true;
    });
    return 0;
  },

  eme_key_status__deps : [ '$Eme' ],
  eme_key_status__proxy : 'sync',
  eme_key_status : function(handle, keyIdPtr) {
    var entry = Eme.sessions.get(handle);
    if (!entry || entry.failed)
      return -3;
    if (entry.statuses.size === 0)
      return -2;
    return Eme.KEY_STATUSES.indexOf(
        entry.statuses.get(Eme.hex(HEAPU8.subarray(keyIdPtr, keyIdPtr + 16))));
  },

  eme_close_session__deps : [ '$Eme' ],
  eme_close_session__proxy : 'sync',
  eme_close_session : function(handle) {
    var entry = Eme.sessions.get(handle);
    if (!entry)
      return;
    Eme.sessions.delete(handle);
    if (entry.session)
      entry.session.close().catch(function() {});
  },
});
