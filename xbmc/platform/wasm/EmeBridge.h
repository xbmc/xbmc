/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>

#include <sys/types.h>

// C interface to the browser's Encrypted Media Extensions, implemented in eme_bridge.js.
// The key sessions live on the browser main thread, and every call below is proxied there.
// Binary add-ons call them through kodi/platform/wasm/Eme.h: an input stream add-on creates a
// session and carries its messages to the licence server and back, and names the session
// "eme_<handle>:<cenc or cbcs>:<default key ID in hexadecimal>" in the crypto session of
// its streams. The media backend then gives the keys to its <video> element, which
// decrypts the samples.

extern "C"
{
  // Whether the browser offers a key system such as "com.widevine.alpha": 1, 0, or -1
  // while it is finding out.
  int eme_probe_key_system(const char* keySystem);

  // Gives the key system the certificate of the licence server, for the sessions created
  // after this call.
  void eme_set_server_certificate(const char* keySystem, const uint8_t* certificate, size_t size);

  // Creates a key session and asks it for a licence request. initDataType is "cenc" for
  // pssh boxes, or "keyids". Returns a handle; the work goes on in the background and the
  // request arrives through eme_read_message(), as do later ones such as a renewal.
  int eme_create_session(const char* keySystem,
                         const char* initDataType,
                         const uint8_t* initData,
                         size_t size);

  // The next message of the session for the licence server. Returns its size, 0 while
  // there is none, or -1 once the session failed. The message is copied and taken off
  // when it fits in `capacity`.
  ssize_t eme_read_message(int handle, uint8_t* buffer, size_t capacity);

  // Hands the answer of the licence server to the session. Returns 0, or -1.
  int eme_update(int handle, const uint8_t* response, size_t size);

  // The state of a 16 byte key ID, a WASM_EME_KEY_STATUS.
  int eme_key_status(int handle, const uint8_t* keyId);

  void eme_close_session(int handle);
}
