/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

/*---AUTO_GEN_PARSE<$$CORE_SYSTEM_NAME:wasm>---*/

#pragma once

#include "../../AddonBase.h"
#include "../../c-api/platform/wasm/eme.h"

#ifdef __cplusplus
namespace kodi
{
namespace platform
{

//==============================================================================
/// @defgroup cpp_kodi_platform_CInterfaceWasmEme class CInterfaceWasmEme
/// @ingroup cpp_kodi_platform
/// @brief **Encrypted Media Extensions of the browser Kodi runs in**\n
/// An input stream add-on gets the keys of a stream with it, and the browser decrypts the
/// stream while it plays. The add-on names the session as
/// "eme_<session>:<cenc or cbcs>:<default key ID in hexadecimal>" in the crypto session of
/// its streams.
///
/// A Kodi without this interface offers no key system.
///
class ATTR_DLL_LOCAL CInterfaceWasmEme
{
public:
  CInterfaceWasmEme()
    : m_interface(static_cast<AddonToKodiFuncTable_wasm_eme*>(
          kodi::addon::GetInterface(INTERFACE_WASM_EME_NAME, INTERFACE_WASM_EME_VERSION)))
  {
  }

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief Whether the browser offers a key system such as "com.widevine.alpha".
  ///
  /// @return 1 if it does, 0 if not, -1 while the browser is finding out
  ///
  inline int ProbeKeySystem(const std::string& keySystem)
  {
    return m_interface ? m_interface->probe_key_system(keySystem.c_str()) : 0;
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief Sets the certificate of the licence server, for the sessions created after
  /// this call.
  ///
  inline void SetServerCertificate(const std::string& keySystem,
                                   const std::vector<uint8_t>& certificate)
  {
    if (m_interface)
      m_interface->set_server_certificate(keySystem.c_str(), certificate.data(),
                                          certificate.size());
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief Creates a key session, which then has a message for the licence server.
  ///
  /// @param[in] initDataType "cenc" for pssh boxes, or "keyids"
  /// @return the session, 0 if there is none
  ///
  inline int CreateSession(const std::string& keySystem,
                           const std::string& initDataType,
                           const std::vector<uint8_t>& initData)
  {
    return m_interface ? m_interface->create_session(keySystem.c_str(), initDataType.c_str(),
                                                     initData.data(), initData.size())
                       : 0;
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief Takes the next message for the licence server, if it fits in the buffer.
  ///
  /// More can come while the stream plays, such as the renewal of a licence.
  ///
  /// @return the size of the message, 0 while there is none, -1 once the session failed
  ///
  inline ssize_t ReadMessage(int session, std::vector<uint8_t>& buffer)
  {
    return m_interface ? m_interface->read_message(session, buffer.data(), buffer.size()) : -1;
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief Gives the session an answer of the licence server.
  ///
  inline bool Update(int session, const std::vector<uint8_t>& response)
  {
    return m_interface && m_interface->update(session, response.data(), response.size()) == 0;
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief The state of a key.
  ///
  /// @param[in] keyId the key ID, 16 bytes
  inline WASM_EME_KEY_STATUS KeyStatus(int session, const std::vector<uint8_t>& keyId)
  {
    if (!m_interface)
      return WASM_EME_KEY_STATUS_SESSION_FAILED;
    return keyId.size() == 16 ? m_interface->key_status(session, keyId.data())
                              : WASM_EME_KEY_STATUS_NOT_FOUND;
  }
  //----------------------------------------------------------------------------

  //============================================================================
  /// @ingroup cpp_kodi_platform_CInterfaceWasmEme
  /// @brief Closes a session.
  ///
  inline void CloseSession(int session)
  {
    if (m_interface)
      m_interface->close_session(session);
  }
  //----------------------------------------------------------------------------

private:
  AddonToKodiFuncTable_wasm_eme* m_interface;
};
//------------------------------------------------------------------------------

} /* namespace platform */
} /* namespace kodi */
#endif /* __cplusplus */
