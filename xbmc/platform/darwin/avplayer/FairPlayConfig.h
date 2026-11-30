/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

class CFileItem;

namespace KODI::DARWIN
{

/*!
 * \brief User agent for every request of a FairPlay item.
 *
 * FairPlay streams are made for Safari, and some services refuse other
 * clients: Irdeto (Paramount+) answers 403 to Kodi's user agent, Apple TV+
 * segments 400. A User-Agent in the license req_headers still wins for the
 * license request.
 */
constexpr const char* FAIRPLAY_USER_AGENT =
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) "
    "Version/18.0 Safari/605.1.15";

/*!
 * \brief FairPlay Streaming license configuration of a playable item.
 *
 * Read from the "com.apple.fps" or "com.apple.fairplay" entry of the
 * "inputstream.adaptive.drm" item property, so add-ons describe FairPlay the same way
 * as any other key system.
 */
struct FairPlayConfig
{
  std::string licenseUrl;
  std::map<std::string, std::string> licenseHeaders;
  //! Application certificate (DER). Fetched from certificateUrl when empty.
  std::string certificate;
  std::string certificateUrl;
  //! Request body template. Empty posts the raw SPC.
  std::string requestData;
  //! Encodings applied to the request body, in order: "base64", "urlenc"
  std::vector<std::string> wrappers;
  //! Decodings applied to the response, in order: "base64", "json"
  std::vector<std::string> unwrappers;
  //! Path of the CKC in a JSON response, e.g. "result/keys/0/ckc"
  std::string jsonPath;
  //! Content identifier template. Empty uses the key URI without its scheme.
  std::string contentId;

  static std::optional<FairPlayConfig> FromItem(const CFileItem& item);
  static std::optional<FairPlayConfig> FromDrmProperty(const std::string& json);

  /*!
   * \brief Exchange a server playback context (SPC) for a content key context (CKC).
   *
   * The license URL and the request body template may use the placeholders
   * {CHA-RAW}, {CHA-B64} and {CHA-B64U} for the SPC (-U is URL encoded),
   * {CONTENT-ID}, and the key URI placeholders described at ContentId().
   */
  bool RequestLicense(const std::string& spc, const std::string& keyUri, std::string& ckc) const;

  /*!
   * \brief Get the content identifier for the key request of a key URI.
   *
   * The template may use {SKD} for the key URI, {SKD-U} for it URL encoded,
   * {SKD-ID} for it without the scheme, {SKD-HOST} for its host and
   * {SKD-PARAM:name} for a query parameter.
   */
  std::string ContentId(const std::string& keyUri) const;

  /*!
   * \brief Get the application certificate, downloading it if needed.
   */
  bool LoadCertificate();
};

/*!
 * \brief Parse "name=value&name2=value2" with URL encoded values.
 */
std::map<std::string, std::string> ParseHeaderString(const std::string& headers);

} // namespace KODI::DARWIN
