/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ADDON
{
class CAddon;
class CAddonType;
} // namespace ADDON

namespace KODI::WEB
{
class CWebViewManager;

//! \brief The setting of a web app whose manifest says it can do without encrypted media, whether
//! it gets it
constexpr const char* SETTING_ENCRYPTED_MEDIA = "encryptedmedia";

//! \brief The setting of a web app whose manifest names the query parameters of its red button,
//! whether the red button hides the app as on a television
constexpr const char* SETTING_RED_BUTTON_HIDES = "redbuttonhides";

//! \brief The setting of a web app whose pages are not HbbTV applications, whether its pages may
//! play video only a software decoder handles
constexpr const char* SETTING_SOFTWARE_VIDEO_DECODING = "softwarevideodecoding";

//! \brief The same for a web app whose pages are HbbTV applications, see
//! WebAppSoftwareDecoding: as for every HbbTV application, or decided for the app
constexpr const char* SETTING_HBBTV_SOFTWARE_VIDEO_DECODING = "hbbtvsoftwarevideodecoding";

//! \brief The values of SETTING_HBBTV_SOFTWARE_VIDEO_DECODING
enum class WebAppSoftwareDecoding
{
  AS_FOR_HBBTV = 0, //!< the PVR setting of HbbTV applications decides
  ALLOWED = 1,
  NOT_ALLOWED = 2,
};

//! \brief The setting of every web app, the uplink its connections leave through, see
//! WebViewSetup::uplink
constexpr const char* SETTING_UPLINK = "uplinkaddress";

//! \brief Whether web apps can be played: a backend runs whose pages the window system shows, see
//! CWebViewManager::CanShowViews()
bool WebAppsSupported(const CWebViewManager& manager);

//! \brief WebAppsSupported() with Kodi's web view manager
bool WebAppsSupported();

//! \brief Whether pages may get key systems for encrypted media, so that a choice whether they
//! get them means something
bool WebKeySystemsSupported(const CWebViewManager& manager);

//! \brief WebKeySystemsSupported() with Kodi's web view manager
bool WebKeySystemsSupported();

//! \brief Whether pages get only the video codecs decoded in hardware unless they are allowed
//! software decoding, so that a choice whether they are means something
bool WebSoftwareDecodingChoiceSupported(const CWebViewManager& manager);

//! \brief WebSoftwareDecodingChoiceSupported() with Kodi's web view manager
bool WebSoftwareDecodingChoiceSupported();

//! \brief Whether a view's connections can leave through an uplink of its own
bool WebUplinkSupported(const CWebViewManager& manager);

//! \brief WebUplinkSupported() with Kodi's web view manager
bool WebUplinkSupported();

//! \brief Whether a web app's manifest says the app can do without encrypted media,
//! <encryptedmedia optional="true"/>
bool WebAppEncryptedMediaOptional(const ADDON::CAddonType& type);

//! \brief Whether a web app's manifest says its pages are HbbTV applications, <hbbtv/>
bool WebAppIsHbbTVApplication(const ADDON::CAddonType& type);

//! \brief The HbbTV organisation and application of a web app's pages, as its manifest names them in
//! decimal or, after 0x, in hexadecimal: <hbbtv orgid="..." appid="..."/>
struct WebAppHbbTVIds
{
  std::optional<uint32_t> organisation;
  std::optional<uint16_t> application;
};

WebAppHbbTVIds WebAppHbbTVApplicationIds(const ADDON::CAddonType& type);

//! \brief Whether a web app's manifest names the HbbTV application of the organisation: its orgid
//! with its appid, or its orgid alone for every application of the organisation
bool WebAppNamesHbbTVApplication(const ADDON::CAddonType& type,
                                 uint32_t organisation,
                                 uint16_t application);

//! \brief Whether a web app's manifest names the query parameters of its start URL that tell the
//! app whether the red button hides it, <redbutton on="..." off="..."/>
bool WebAppHasRedButton(const ADDON::CAddonType& type);

//! \brief The text of the first \p element of a web app's manifest whose id is \p id
std::string WebAppElement(const ADDON::CAddonType& type,
                          const std::string& element,
                          const std::string& id);

//! \brief Where a web app starts: the starturl that its setting of that name picks, else the
//! manifest's default, with the query parameter that its red button setting picks
std::string WebAppStartUrl(ADDON::CAddon& webapp);

//! \brief The shared content filter lists a web app names
std::vector<std::string> WebAppContentFilterLists(const ADDON::CAddon& webapp);

//! \brief The shared content filter lists the enabled web apps name
std::vector<std::string> EnabledWebAppContentFilterLists();

//! \brief The shared content filter lists the web app \p id names, if it is enabled
std::vector<std::string> EnabledWebAppContentFilterLists(const std::string& id);

/*!
 * \brief The view of a web app as its manifest describes it: start URL, user agent, viewport,
 * user scripts, content filters and the app's own storage profile; encrypted media unless the
 * manifest says the app can do without it and the user did not allow it; software video decoding
 * where the user allows it; the uplink the user chose. An app whose settings cannot be loaded has
 * none, since its view would leave through another uplink than the one chosen.
 *
 * \param[out] failed The file of the app that is missing or cannot be used, as the manifest names
 * it, when the result is false.
 */
bool WebAppViewSetup(ADDON::CAddon& webapp, WebViewSetup& setup, std::string& failed);

//! \brief Whether two addresses name the same page: the same host and path, whatever their
//! scheme, query or fragment
bool IsSamePage(std::string_view url, std::string_view other);

//! \brief Every address a web app may start at: its starturl elements and the manifest's default
std::vector<std::string> WebAppStartUrls(const ADDON::CAddon& webapp);

//! \brief The URLs of a web app's <handles> elements, http or https URLs without query or
//! fragment. <handles> came with kodi.webapp 2.1.0, so an app that declares it imports kodi.webapp
//! at 2.1.0 or later. A deep link to one reaches the app as given: Kodi loads the URL, and the
//! app's userscript, which runs in every main-frame document, maps it to the app's page, no
//! template or URL rewriting in Kodi
std::vector<std::string> WebAppHandledUrls(const ADDON::CAddon& webapp);

//! \brief Whether \p url is the page \p pattern names or one under it: the same protocol (http or
//! https), host and port, and the pattern's path empty, ending in /, or followed in the url's
//! path by /
bool IsUnderPage(std::string_view url, std::string_view pattern);

//! \brief Whether a web app opens \p url: one of its start pages, or a page under a URL its
//! manifest declares with <handles>
bool WebAppOpensUrl(const ADDON::CAddon& webapp, const std::string& url);

//! \brief The enabled web app that may start at the page of \p url, if there is one
std::shared_ptr<ADDON::CAddon> EnabledWebAppOfPage(const std::string& url);

//! \brief The enabled web app that names the HbbTV application of the organisation, if there is one
std::shared_ptr<ADDON::CAddon> EnabledWebAppOfHbbTVApplication(uint32_t organisation,
                                                               uint16_t application);

} // namespace KODI::WEB
