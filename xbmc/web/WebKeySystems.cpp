/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebKeySystems.h"

#include "utils/JSONVariantWriter.h"
#include "utils/RandomToken.h"
#include "utils/Variant.h"

#include <algorithm>
#include <array>

using namespace KODI::WEB;

namespace
{
constexpr std::string_view REPORT_PREFIX = "kodi-key-systems:";

struct KeySystemProbe
{
  const char* name;
  const char* engineName; //!< as navigator.requestMediaKeySystemAccess() takes it
};

constexpr std::array<KeySystemProbe, 5> PROBES = {{
    {KEY_SYSTEM_WIDEVINE, "com.widevine.alpha"},
    {KEY_SYSTEM_PLAYREADY, "com.microsoft.playready"},
    {KEY_SYSTEM_WISEPLAY, "com.huawei.wiseplay"},
    {KEY_SYSTEM_FAIRPLAY, "com.apple.fps"},
    {KEY_SYSTEM_CLEARKEY, "org.w3.clearkey"},
}};

// A key system with robustness levels is asked at its weakest first, which every engine's Widevine
// takes, since Chromium warns the page of a Widevine request without one; the stronger levels are
// asked only once it answered, so that a key system the engine lacks costs a single request.
// Widevine's levels, strongest first.
constexpr const char* PROBE_SCRIPT =
    R"JS((function (prompt, requestAccess, marker, probes, secret) {
  var levels = {'com.widevine.alpha': ['HW_SECURE_ALL', 'HW_SECURE_DECODE', 'HW_SECURE_CRYPTO',
                                       'SW_SECURE_DECODE', 'SW_SECURE_CRYPTO']};
  function access(keySystem, robustness) {
    return requestAccess(keySystem, [{
      videoCapabilities: [{contentType: 'video/mp4; codecs="avc1.42E01E"', robustness: robustness},
                          {contentType: 'video/webm; codecs="vp9"', robustness: robustness}]
    }]).then(function () { return true; }, function () { return false; });
  }
  function strongest(keySystem, remaining, weakest) {
    if (!remaining.length)
      return Promise.resolve(weakest);
    return access(keySystem, remaining[0]).then(function (offered) {
      return offered ? remaining[0] : strongest(keySystem, remaining.slice(1), weakest);
    });
  }
  function probe(entry) {
    var known = levels[entry[1]] || [];
    var weakest = known.length ? known[known.length - 1] : '';
    return access(entry[1], weakest).then(function (offered) {
      if (!offered)
        return null;
      return strongest(entry[1], known.slice(0, -1), weakest).then(function (robustness) {
        return entry[0] + '=' + robustness;
      });
    });
  }
  var found = requestAccess ? Promise.all(probes.map(probe)) : Promise.resolve([]);
  found.then(function (keySystems) {
    prompt(marker, 'kodi-key-systems:' + secret + ':' +
                   keySystems.filter(function (k) { return k; }).join(';'));
  });
})(window.prompt.bind(window),
   navigator.requestMediaKeySystemAccess && navigator.requestMediaKeySystemAccess.bind(navigator),
)JS";

std::string Quoted(const std::string& text)
{
  std::string quoted;
  CJSONVariantWriter::Write(CVariant{text}, quoted, true);
  return quoted;
}
} // namespace

std::string KODI::WEB::KeySystemsProbeScript(const std::string& prompt, const std::string& secret)
{
  CVariant probes(CVariant::VariantTypeArray);
  for (const KeySystemProbe& probe : PROBES)
  {
    CVariant entry(CVariant::VariantTypeArray);
    entry.push_back(probe.name);
    entry.push_back(probe.engineName);
    probes.push_back(entry);
  }
  std::string probesJson;
  CJSONVariantWriter::Write(probes, probesJson, true);
  return PROBE_SCRIPT + Quoted(prompt) + ", " + probesJson + ", " + Quoted(secret) + ");\n";
}

bool KODI::WEB::ParseKeySystemsReport(std::string_view body,
                                      const std::string& secret,
                                      std::optional<std::vector<WebKeySystem>>& keySystems)
{
  if (!body.starts_with(REPORT_PREFIX))
    return false;

  keySystems.reset();
  std::string_view rest = body.substr(REPORT_PREFIX.size());
  const size_t secretEnd = rest.find(':');
  if (secretEnd == std::string_view::npos ||
      !KODI::UTILITY::RandomTokenMatches(secret, std::string(rest.substr(0, secretEnd))))
    return true;

  rest.remove_prefix(secretEnd + 1);
  std::vector<WebKeySystem>& reported = keySystems.emplace();
  while (!rest.empty())
  {
    const size_t end = std::min(rest.find(';'), rest.size());
    const std::string_view entry = rest.substr(0, end);
    rest.remove_prefix(std::min(end + 1, rest.size()));

    const size_t equals = entry.find('=');
    if (equals == std::string_view::npos)
      continue;

    const std::string_view name = entry.substr(0, equals);
    const bool known = std::ranges::any_of(PROBES, [name](const KeySystemProbe& probe)
                                           { return name == probe.name; });
    const bool repeated = std::ranges::any_of(reported, [name](const WebKeySystem& keySystem)
                                              { return name == keySystem.name; });
    if (known && !repeated)
      reported.push_back({std::string(name), std::string(entry.substr(equals + 1))});
  }
  return true;
}
