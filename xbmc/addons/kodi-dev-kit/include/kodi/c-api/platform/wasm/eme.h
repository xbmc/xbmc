/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

/*---AUTO_GEN_PARSE<$$CORE_SYSTEM_NAME:wasm>---*/

#ifndef C_API_PLATFORM_WASM_EME_H
#define C_API_PLATFORM_WASM_EME_H

#include <stddef.h>
#include <stdint.h>

#include <sys/types.h>

#define INTERFACE_WASM_EME_NAME "WASM_EME"
#define INTERFACE_WASM_EME_VERSION "1.0.0"
#define INTERFACE_WASM_EME_VERSION_MIN "1.0.0"

#ifdef __cplusplus
extern "C"
{
#endif /* __cplusplus */

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief **The state of a key**\n
  /// The values from 0 on are those of
  /// [MediaKeyStatus](https://www.w3.org/TR/encrypted-media-2/#dom-mediakeystatus).
  ///
  typedef enum WASM_EME_KEY_STATUS
  {
    /// The session failed
    WASM_EME_KEY_STATUS_SESSION_FAILED = -3,
    /// The session has no keys yet
    WASM_EME_KEY_STATUS_NO_KEYS = -2,
    /// The session has keys, but not this one
    WASM_EME_KEY_STATUS_NOT_FOUND = -1,
    WASM_EME_KEY_STATUS_USABLE = 0,
    WASM_EME_KEY_STATUS_EXPIRED = 1,
    WASM_EME_KEY_STATUS_RELEASED = 2,
    WASM_EME_KEY_STATUS_OUTPUT_RESTRICTED = 3,
    WASM_EME_KEY_STATUS_OUTPUT_DOWNSCALED = 4,
    WASM_EME_KEY_STATUS_USABLE_IN_FUTURE = 5,
    WASM_EME_KEY_STATUS_PENDING = 6,
    WASM_EME_KEY_STATUS_INTERNAL_ERROR = 7,
  } WASM_EME_KEY_STATUS;
  //----------------------------------------------------------------------------

  struct AddonToKodiFuncTable_wasm_eme
  {
    int (*probe_key_system)(const char* key_system);
    void (*set_server_certificate)(const char* key_system, const uint8_t* certificate, size_t size);
    int (*create_session)(const char* key_system,
                          const char* init_data_type,
                          const uint8_t* init_data,
                          size_t size);
    ssize_t (*read_message)(int session, uint8_t* buffer, size_t capacity);
    int (*update)(int session, const uint8_t* response, size_t size);
    enum WASM_EME_KEY_STATUS (*key_status)(int session, const uint8_t* key_id);
    void (*close_session)(int session);
  };

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* !C_API_PLATFORM_WASM_EME_H */
