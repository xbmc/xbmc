/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FairPlayConfig.h"

#include "FileItem.h"
#include "URL.h"
#include "filesystem/CurlFile.h"
#include "utils/Base64.h"
#include "utils/JSONVariantParser.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

namespace
{
constexpr const char* PROP_DRM = "inputstream.adaptive.drm";
// EME name, which may carry a version suffix
constexpr const char* KEY_SYSTEM_PREFIX = "com.apple.fps";
// Name inputstream.adaptive uses
constexpr const char* KEY_SYSTEM_ISA = "com.apple.fairplay";

// The system fails a key request that is unanswered after 20 seconds with an error that names
// no cause, so the requests made to answer it have to give up first.
constexpr int REQUEST_TIMEOUT_SECONDS = 15;

constexpr std::string_view SKD_SCHEME = "skd://";
constexpr std::string_view PARAM_PLACEHOLDER = "{SKD-PARAM:";

std::string GetQueryParameter(const std::string& uri, const std::string& name)
{
  const size_t query = uri.find('?');
  if (query == std::string::npos)
    return "";

  for (const std::string& parameter : StringUtils::Split(uri.substr(query + 1), '&'))
  {
    const size_t pos = parameter.find('=');
    if (pos != std::string::npos && parameter.substr(0, pos) == name)
      return CURL::Decode(parameter.substr(pos + 1));
  }
  return "";
}

void ReplaceKeyUriPlaceholders(std::string& text, const std::string& keyUri)
{
  const std::string id =
      StringUtils::StartsWith(keyUri, SKD_SCHEME) ? keyUri.substr(SKD_SCHEME.size()) : keyUri;

  size_t start;
  while ((start = text.find(PARAM_PLACEHOLDER)) != std::string::npos)
  {
    const size_t end = text.find('}', start);
    if (end == std::string::npos)
      break;
    const size_t nameStart = start + PARAM_PLACEHOLDER.size();
    text.replace(start, end - start + 1,
                 GetQueryParameter(keyUri, text.substr(nameStart, end - nameStart)));
  }

  StringUtils::Replace(text, "{SKD-HOST}", id.substr(0, id.find_first_of("/?;:")));
  StringUtils::Replace(text, "{SKD-ID}", id);
  StringUtils::Replace(text, "{SKD-U}", CURL::Encode(keyUri));
  StringUtils::Replace(text, "{SKD}", keyUri);
}

std::vector<std::string> SplitList(const std::string& list)
{
  std::vector<std::string> values;
  for (std::string value : StringUtils::Split(list, ','))
  {
    StringUtils::Trim(value);
    if (!value.empty())
      values.emplace_back(std::move(value));
  }
  return values;
}

bool ExtractJson(const std::string& json, const std::string& path, std::string& value)
{
  CVariant data;
  if (!CJSONVariantParser::Parse(json, data))
    return false;

  const CVariant* node = &data;
  for (const std::string& key : StringUtils::Split(path, '/'))
  {
    if (key.empty())
      continue;
    if (node->isArray())
    {
      const unsigned int index = static_cast<unsigned int>(std::strtoul(key.c_str(), nullptr, 10));
      if (index >= node->size())
        return false;
      node = &(*node)[index];
    }
    else if (node->isObject() && node->isMember(key))
      node = &(*node)[key];
    else
      return false;
  }

  if (!node->isString())
    return false;
  value = node->asString();
  return true;
}
} // namespace

namespace KODI::DARWIN
{

std::map<std::string, std::string> ParseHeaderString(const std::string& headers)
{
  std::map<std::string, std::string> result;
  for (const std::string& header : StringUtils::Split(headers, '&'))
  {
    const size_t pos = header.find('=');
    if (pos == std::string::npos || pos == 0)
      continue;
    std::string name = header.substr(0, pos);
    result[StringUtils::Trim(name)] = CURL::Decode(header.substr(pos + 1));
  }
  return result;
}

std::optional<FairPlayConfig> FairPlayConfig::FromItem(const CFileItem& item)
{
  if (!item.HasProperty(PROP_DRM))
    return std::nullopt;
  return FromDrmProperty(item.GetProperty(PROP_DRM).asString());
}

std::optional<FairPlayConfig> FairPlayConfig::FromDrmProperty(const std::string& json)
{
  CVariant data;
  if (!CJSONVariantParser::Parse(json, data) || !data.isObject())
    return std::nullopt;

  for (auto it = data.begin_map(); it != data.end_map(); ++it)
  {
    if ((!StringUtils::StartsWith(it->first, KEY_SYSTEM_PREFIX) && it->first != KEY_SYSTEM_ISA) ||
        !it->second.isObject())
      continue;

    const CVariant& license = it->second["license"];
    FairPlayConfig config;
    config.licenseUrl = license["server_url"].asString();
    config.licenseHeaders = ParseHeaderString(license["req_headers"].asString());
    config.certificate = Base64::Decode(license["server_certificate"].asString());
    config.certificateUrl = license["server_certificate_url"].asString();
    config.requestData = Base64::Decode(license["req_data"].asString());
    config.wrappers = SplitList(license["wrapper"].asString());
    config.unwrappers = SplitList(license["unwrapper"].asString());
    config.jsonPath = license["unwrapper_params"]["path_data"].asString();
    config.contentId = license["content_id"].asString();

    if (config.licenseUrl.empty() || (config.certificate.empty() && config.certificateUrl.empty()))
    {
      CLog::Log(LOGERROR,
                "FairPlayConfig: \"{}\" needs license server_url and "
                "server_certificate or server_certificate_url",
                it->first);
      return std::nullopt;
    }
    return config;
  }
  return std::nullopt;
}

bool FairPlayConfig::LoadCertificate()
{
  if (!certificate.empty())
    return true;

  XFILE::CCurlFile curl;
  curl.SetUserAgent(FAIRPLAY_USER_AGENT);
  curl.SetTimeout(REQUEST_TIMEOUT_SECONDS);
  curl.SetLowSpeedTime(REQUEST_TIMEOUT_SECONDS);
  if (!curl.Get(certificateUrl, certificate) || certificate.empty())
  {
    CLog::Log(LOGERROR, "FairPlayConfig: unable to download the application certificate");
    certificate.clear();
    return false;
  }
  return true;
}

std::string FairPlayConfig::ContentId(const std::string& keyUri) const
{
  std::string id = contentId.empty() ? "{SKD-ID}" : contentId;
  ReplaceKeyUriPlaceholders(id, keyUri);
  return id;
}

bool FairPlayConfig::RequestLicense(const std::string& spc,
                                    const std::string& keyUri,
                                    std::string& ckc) const
{
  // The key request is replaced last, it is binary and must not be scanned.
  const std::string id = ContentId(keyUri);
  const auto expand = [&](std::string text)
  {
    ReplaceKeyUriPlaceholders(text, keyUri);
    StringUtils::Replace(text, "{CONTENT-ID}", id);
    StringUtils::Replace(text, "{CHA-B64U}", CURL::Encode(Base64::Encode(spc)));
    StringUtils::Replace(text, "{CHA-B64}", Base64::Encode(spc));
    StringUtils::Replace(text, "{CHA-RAW}", spc);
    return text;
  };

  const std::string url = expand(licenseUrl);
  std::string body = expand(requestData.empty() ? "{CHA-RAW}" : requestData);
  for (const std::string& wrapper : wrappers)
  {
    if (wrapper == "base64")
      body = Base64::Encode(body);
    else if (wrapper == "urlenc")
      body = CURL::Encode(body);
  }

  XFILE::CCurlFile curl;
  curl.SetUserAgent(FAIRPLAY_USER_AGENT);
  curl.SetTimeout(REQUEST_TIMEOUT_SECONDS);
  curl.SetLowSpeedTime(REQUEST_TIMEOUT_SECONDS);
  curl.SetMimeType("application/octet-stream");
  for (const auto& [name, value] : licenseHeaders)
    curl.SetRequestHeader(name, value);

  // With a JSON response, keep the body of an HTTP error: it lacks the configured path, so the
  // request still fails, and the logged start of it usually names the reason.
  CURL target(url);
  if (std::find(unwrappers.begin(), unwrappers.end(), "json") != unwrappers.end())
    target.SetProtocolOption("failonerror", "false");

  std::string response;
  if (!curl.Post(target.Get(), body, response) || response.empty())
  {
    CLog::Log(LOGERROR, "FairPlayConfig: license request failed");
    return false;
  }

  for (const std::string& unwrapper : unwrappers)
  {
    if (unwrapper == "json")
    {
      std::string value;
      if (!ExtractJson(response, jsonPath, value))
      {
        // The start of the response usually says why, for example an error object.
        CLog::Log(LOGERROR, "FairPlayConfig: no value at \"{}\" in the license response: {}",
                  jsonPath, response.substr(0, 400));
        return false;
      }
      response = std::move(value);
    }
    else if (unwrapper == "base64")
    {
      // Some servers put the base64 data in a <ckc> element.
      StringUtils::Replace(response, "<ckc>", "");
      StringUtils::Replace(response, "</ckc>", "");
      response = Base64::Decode(StringUtils::Trim(response));
    }
  }

  ckc = std::move(response);
  return !ckc.empty();
}

} // namespace KODI::DARWIN
