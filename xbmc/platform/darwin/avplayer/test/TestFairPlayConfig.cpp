/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "URL.h"

#include "platform/darwin/avplayer/FairPlayConfig.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::DARWIN;

namespace
{
constexpr const char* KEY_URI = "skd://keys.example.com/asset/42?kid=ab%20cd&x=1";

std::string Drm(const std::string& keySystem, const std::string& license)
{
  return "{\"" + keySystem + "\":{\"license\":{" + license + "}}}";
}

constexpr const char* MINIMAL = "\"server_url\":\"https://license.example.com/fps\","
                                "\"server_certificate_url\":\"https://license.example.com/cert\"";
} // namespace

TEST(TestFairPlayConfig, ParseHeaderString)
{
  const std::map<std::string, std::string> headers =
      ParseHeaderString("Authorization=Bearer%20abc&X-Token=a%3Db&novalue&=noname");

  ASSERT_EQ(2U, headers.size());
  EXPECT_EQ("Bearer abc", headers.at("Authorization"));
  EXPECT_EQ("a=b", headers.at("X-Token"));
}

TEST(TestFairPlayConfig, KeySystemNames)
{
  EXPECT_TRUE(FairPlayConfig::FromDrmProperty(Drm("com.apple.fps", MINIMAL)));
  EXPECT_TRUE(FairPlayConfig::FromDrmProperty(Drm("com.apple.fps.1_0", MINIMAL)));
  EXPECT_TRUE(FairPlayConfig::FromDrmProperty(Drm("com.apple.fairplay", MINIMAL)));
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty(Drm("com.widevine.alpha", MINIMAL)));
}

TEST(TestFairPlayConfig, FairPlayAmongOtherKeySystems)
{
  const std::string json =
      "{\"com.widevine.alpha\":{\"license\":{\"server_url\":\"https://wv.example.com\"}},"
      "\"com.apple.fps\":{\"license\":{" +
      std::string(MINIMAL) + "}}}";

  const std::optional<FairPlayConfig> config = FairPlayConfig::FromDrmProperty(json);
  ASSERT_TRUE(config);
  EXPECT_EQ("https://license.example.com/fps", config->licenseUrl);
}

TEST(TestFairPlayConfig, RejectsIncompleteOrInvalid)
{
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty(""));
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty("not json"));
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty("[]"));
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty("{\"com.apple.fps\":\"text\"}"));
  // No certificate
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty(
      Drm("com.apple.fps", "\"server_url\":\"https://license.example.com/fps\"")));
  // No license server
  EXPECT_FALSE(FairPlayConfig::FromDrmProperty(
      Drm("com.apple.fps", "\"server_certificate_url\":\"https://license.example.com/cert\"")));
}

TEST(TestFairPlayConfig, LicenseFields)
{
  // "Y2VydA==" is "cert", "c3BjPXtDSEEtQjY0VX0=" is "spc={CHA-B64U}"
  const std::optional<FairPlayConfig> config = FairPlayConfig::FromDrmProperty(
      Drm("com.apple.fps", "\"server_url\":\"https://license.example.com/fps?id={CONTENT-ID}\","
                           "\"server_certificate\":\"Y2VydA==\","
                           "\"req_headers\":\"Authorization=Bearer%20abc\","
                           "\"req_data\":\"c3BjPXtDSEEtQjY0VX0=\","
                           "\"wrapper\":\"base64, urlenc\","
                           "\"unwrapper\":\"json,base64\","
                           "\"unwrapper_params\":{\"path_data\":\"result/keys/0/ckc\"},"
                           "\"content_id\":\"{SKD-HOST}\""));

  ASSERT_TRUE(config);
  EXPECT_EQ("https://license.example.com/fps?id={CONTENT-ID}", config->licenseUrl);
  EXPECT_EQ("cert", config->certificate);
  EXPECT_TRUE(config->certificateUrl.empty());
  ASSERT_EQ(1U, config->licenseHeaders.size());
  EXPECT_EQ("Bearer abc", config->licenseHeaders.at("Authorization"));
  EXPECT_EQ("spc={CHA-B64U}", config->requestData);
  EXPECT_EQ((std::vector<std::string>{"base64", "urlenc"}), config->wrappers);
  EXPECT_EQ((std::vector<std::string>{"json", "base64"}), config->unwrappers);
  EXPECT_EQ("result/keys/0/ckc", config->jsonPath);
  EXPECT_EQ("{SKD-HOST}", config->contentId);
}

TEST(TestFairPlayConfig, FromItem)
{
  CFileItem item;
  EXPECT_FALSE(FairPlayConfig::FromItem(item));

  item.SetProperty("avplayer.drm", Drm("com.apple.fps", MINIMAL));
  const std::optional<FairPlayConfig> config = FairPlayConfig::FromItem(item);
  ASSERT_TRUE(config);
  EXPECT_EQ("https://license.example.com/cert", config->certificateUrl);
}

TEST(TestFairPlayConfig, ContentIdDefault)
{
  FairPlayConfig config;
  EXPECT_EQ("keys.example.com/asset/42?kid=ab%20cd&x=1", config.ContentId(KEY_URI));
  EXPECT_EQ("no-scheme", config.ContentId("no-scheme"));
}

TEST(TestFairPlayConfig, ContentIdTemplate)
{
  FairPlayConfig config;

  config.contentId = "{SKD}";
  EXPECT_EQ(KEY_URI, config.ContentId(KEY_URI));

  config.contentId = "{SKD-U}";
  EXPECT_EQ(std::string::npos, config.ContentId(KEY_URI).find('/'));
  EXPECT_EQ(KEY_URI, CURL::Decode(config.ContentId(KEY_URI)));

  config.contentId = "{SKD-HOST}";
  EXPECT_EQ("keys.example.com", config.ContentId(KEY_URI));

  config.contentId = "id-{SKD-PARAM:kid}-{SKD-PARAM:x}-{SKD-PARAM:missing}";
  EXPECT_EQ("id-ab cd-1-", config.ContentId(KEY_URI));
}

TEST(TestFairPlayConfig, ParameterValuesAreNotTemplates)
{
  FairPlayConfig config;
  config.contentId = "{SKD-PARAM:p}-{SKD-PARAM:q}";
  EXPECT_EQ("{SKD-PARAM:p}-42", config.ContentId("skd://asset?p=%7BSKD-PARAM%3Ap%7D&q=42"));
}
