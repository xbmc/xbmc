/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Eme.h"

#include "addons/interfaces/AddonBase.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/platform/wasm/eme.h"

#include "platform/wasm/EmeBridge.h"

namespace
{
// The bridge functions are JavaScript, which has no address that is the same in all threads.
AddonToKodiFuncTable_wasm_eme functionTable = {
    .probe_key_system = [](const char* keySystem) { return eme_probe_key_system(keySystem); },
    .set_server_certificate = [](const char* keySystem, const uint8_t* certificate, size_t size)
    { eme_set_server_certificate(keySystem, certificate, size); },
    .create_session =
        [](const char* keySystem, const char* initDataType, const uint8_t* initData, size_t size)
    { return eme_create_session(keySystem, initDataType, initData, size); },
    .read_message = [](int session, uint8_t* buffer, size_t capacity) -> ssize_t
    { return eme_read_message(session, buffer, capacity); },
    .update = [](int session, const uint8_t* response, size_t size)
    { return eme_update(session, response, size); },
    .key_status = [](int session, const uint8_t* keyId)
    { return static_cast<WASM_EME_KEY_STATUS>(eme_key_status(session, keyId)); },
    .close_session = [](int session) { eme_close_session(session); },
};
} // namespace

namespace ADDON
{

void Interface_WasmEme::Register()
{
  Interface_Base::RegisterInterface(Get);
}

void* Interface_WasmEme::Get(const std::string& name, const std::string& version)
{
  if (name == INTERFACE_WASM_EME_NAME && version >= INTERFACE_WASM_EME_VERSION_MIN &&
      version <= INTERFACE_WASM_EME_VERSION)
    return &functionTable;

  return nullptr;
}

} // namespace ADDON
