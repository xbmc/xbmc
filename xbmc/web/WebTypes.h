/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/keyboard/XBMC_keyboard.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI::WEB
{

//! Names one view for its whole life. Kodi assigns it; 0 is no view.
using WebViewId = unsigned int;
constexpr WebViewId INVALID_WEB_VIEW = 0;

//! Names one request a view's page or engine made, unique per view.
using WebRequestId = uint64_t;

/*!
 * What a backend offers. Each answer holds at the moment of the call.
 */
enum class WebCapability
{
  STORAGE_PROFILES, //!< views of different storage profiles share no cookies or storage
  //! Kodi takes the pointer and touch input and the backend passes it to the page in the area of
  //! the shown view, see IWebBackend::SetViewPointerArea(); elsewhere the platform hands its input
  //! to the page itself
  INPUT_FROM_KODI,
  //! pages may get key systems of the platform's DRM, such as Widevine on Android; each document
  //! reports those it can use, see CWebViewManager::GetViewKeySystems()
  PLATFORM_KEY_SYSTEMS,
  //! the engine decrypts with the Widevine CDM Kodi installs, see IWebBackend::SetCdmDirectory();
  //! where the engine tells it when it starts, known once it started, see IWebBackend::AwaitEngine()
  CDM_FROM_KODI,
  //! the running engine, as it tells when it starts, hands the decoded frames of a page's video to
  //! Kodi, which shows them on its video layer under the page; the view manager offers that where
  //! the window system shows a page's video there, as the render method that puts Kodi's own video
  //! on a display plane does, see PageLayerCaps::pageVideoOnVideoLayer and
  //! CWebViewManager::OfferVideoLayer()
  VIDEO_LAYER,
  //! the engine offers pages only the video codecs it decodes in hardware unless a view's setup
  //! allows software decoding, see WebViewSetup::softwareVideoDecoding
  SOFTWARE_DECODING_CHOICE,
  //! the engine binds a view's connections to the uplink its setup names, see
  //! WebViewSetup::uplink; where the engine tells it when it starts, known once it started
  UPLINK,
  //! the running engine, as it tells when it starts, plays pages' audio as streams of Kodi's audio
  //! engine, so Kodi's volume and mute apply to it as to Kodi's own audio; elsewhere pages play
  //! through the platform's mixer, beside Kodi's audio and out of reach of its volume and mute
  AUDIO_THROUGH_KODI,
  //! the backend enters text into the focused field of a page whatever frame holds it, see
  //! IWebBackend::EnterText(); elsewhere only in the main frame and in frames of its origin
  TEXT_ENTRY_IN_ANY_FRAME,
};

/*!
 * How the video of a view's page reaches the screen.
 */
enum class WebMediaPath
{
  ENGINE, //!< the engine decodes the video and draws it into the page
  //! the engine decodes the video and Kodi shows the frames on its video layer, under a hole the
  //! page leaves for them, see WebCapability::VIDEO_LAYER
  VIDEO_LAYER,
  //! Kodi's player fetches and decodes the media the page names, as the page's owner asks it to,
  //! and shows them under the page; no backend or owner offers it
  KODI_PLAYER,
};

/*!
 * How to show a frame of a page's video on Kodi's video layer.
 */
struct WebVideoFormat
{
  //! pixel aspect ratio
  uint32_t parN{1};
  uint32_t parD{1};
  AVColorSpace colorSpace{AVCOL_SPC_UNSPECIFIED};
  bool fullRange{false};
  AVColorPrimaries primaries{AVCOL_PRI_UNSPECIFIED};
  AVColorTransferCharacteristic transfer{AVCOL_TRC_UNSPECIFIED};
};

/*!
 * What an engine that runs as a process of its own reports it can do when it starts.
 */
struct WebEngineAbilities
{
  std::string engine; //!< the engine and its version, such as "WPE WebKit 2.54.5"
  std::string product; //!< the engine's product token for a User-Agent, such as
  //!< "AppleWebKit/605.1.15 (KHTML, like Gecko)"
  bool encryptedMedia{false}; //!< pages have the API of encrypted media
  bool cdmFromKodi{false}; //!< see WebCapability::CDM_FROM_KODI
  bool uplink{false}; //!< see WebCapability::UPLINK
  //! pages' video goes to Kodi's video socket, which Kodi named, see WebCapability::VIDEO_LAYER
  bool videoToKodi{false};
  //! pages' audio goes to Kodi's audio socket, which Kodi named, see
  //! WebCapability::AUDIO_THROUGH_KODI
  bool audioToKodi{false};
  //! the engine applies Kodi's content rules itself, see ContentRules; for any other the backend
  //! decides each load
  bool contentRules{false};

  bool operator==(const WebEngineAbilities&) const = default;
};

/*!
 * A script run in every document at document start, before the page's scripts.
 */
struct WebScript
{
  std::string source;
  bool allFrames{false}; //!< in every frame, not only in the main frame
};

/*!
 * Content blocker rules of a view's own, see ConvertAdblockFilters().
 */
struct WebContentFilter
{
  std::string name; //!< tells the filters of a view apart
  std::string rules; //!< Kodi's content rules, see ContentRules
};

/*!
 * How a view is configured before it loads its first page.
 */
struct WebViewSetup
{
  //! Cookies, storage and cache of the view. Views of different profiles share none of them
  //! where the backend offers WebCapability::STORAGE_PROFILES.
  std::string storageProfile;
  //! The User-Agent the view presents, empty for the engine's own.
  std::string userAgent;
  //! Header fields added to the requests of LoadUrl(), as name and value.
  std::vector<std::pair<std::string, std::string>> loadHeaders;
  //! The CSS viewport the pages are written for, 0 for the view's size. The page is zoomed to
  //! fit the view, aspect ratio kept.
  unsigned int viewportWidth{0};
  unsigned int viewportHeight{0};
  //! Run in order.
  std::vector<WebScript> documentStartScripts;
  //! Applied with the shared lists of contentFilterLists before the first page loads.
  std::vector<WebContentFilter> contentFilters;
  //! Shared content filter lists, see IWebBackend::SetContentFilterList().
  std::vector<std::string> contentFilterLists;
  //! Show what is behind the view where the page draws nothing.
  bool transparent{false};
  //! The message of window.prompt() that marks a page request to the view's owner, empty if the
  //! owner takes none.
  std::string pageRequestPrompt;
  //! URL schemes whose requests the view's owner answers.
  std::vector<std::string> ownedSchemes;
  //! Ask the owner for main-frame documents before the engine loads them: for every document where
  //! the engine asks before it sends the request, for those it cannot show where it asks on the
  //! response.
  bool documentRequests{false};
  //! Offer the pages the key systems of encrypted media. Without, the manager takes the API from
  //! every frame's documents, and a backend whose platform asks per view denies them too.
  bool encryptedMedia{true};
  //! Offer the pages the video codecs only a software decoder handles too, where the backend
  //! offers WebCapability::SOFTWARE_DECODING_CHOICE; elsewhere the engine decides. Video that a DRM
  //! module decodes itself is not affected.
  bool softwareVideoDecoding{false};
  //! The uplink every connection of the view leaves through: an IPv4 address, an IPv4 subnet such
  //! as 192.168.5.0/24 or an interface name, resolved for each connection; empty for the system's
  //! routing. The views of a storage profile share its uplink. A view whose uplink the backend
  //! cannot bind its connections to, or whose storage profile is in use with another uplink, is
  //! unavailable.
  std::string uplink;
};

/*!
 * A main-frame document the engine is about to load.
 */
struct WebDocumentRequest
{
  std::string url;
  //! The MIME type of the response, empty when the engine asks before it sent the request.
  std::string mimeType;
  //! The value of the Cookie header the engine would send, empty for none.
  std::string cookies;
};

/*!
 * A main-frame document the owner supplies in place of the engine's own load.
 */
struct WebDocument
{
  std::string url; //!< where the document came from, after redirects
  std::string mimeType;
  std::string charset;
  std::string body;
  std::vector<std::string> setCookies; //!< values of Set-Cookie headers for the view to keep
};

/*!
 * A resource of an owned scheme, see WebViewSetup::ownedSchemes.
 */
struct WebResource
{
  std::string mimeType;
  std::string charset;
  std::string body;
  bool noStore{false}; //!< the response carries Cache-Control: no-store
};

/*!
 * A step in the history of a view, see IWebBackend::Navigate().
 */
enum class WebNavigation
{
  BACK,
  FORWARD,
  RELOAD,
};

/*!
 * Where the main frame of a view is, as its engine reported last.
 */
struct WebNavigationState
{
  std::string url;
  std::string title;
  bool canGoBack{false};
  bool canGoForward{false};

  bool operator==(const WebNavigationState&) const = default;
};

//! What the enter key of a text field does, by the keywords of HTML's enterkeyhint
enum class WebEnterKey
{
  ENTER, //!< "enter"
  DONE, //!< "done"
  GO, //!< "go"
  NEXT, //!< "next"
  PREVIOUS, //!< "previous"
  SEARCH, //!< "search"
  SEND, //!< "send"
};

/*!
 * A field of a view's page that takes text and has the focus, as the page reports it, see
 * CWebViewManager::GetViewTextField().
 */
struct WebTextField
{
  //! The type of an input element, such as "search" or "password", else "textarea" or "editable"
  std::string type;
  //! What the field holds; empty for a hidden field
  std::string text;
  bool hidden{false}; //!< what the field holds is not shown, as in a password field
  //! Kodi's keyboard may edit the field: it is neither read-only nor without a virtual keyboard
  //! (inputmode "none"), and the backend reaches its frame, see IWebBackend::EnterText()
  bool editable{false};
  //! The field is in the main frame or in a frame of the main frame's origin
  bool reachable{false};
  //! The user tapped or clicked the field; a report of that, not a state
  bool activated{false};
  WebEnterKey enterKey{WebEnterKey::DONE}; //!< what the page's enter key does in the field

  bool operator==(const WebTextField&) const = default;
};

/*!
 * A key event a view got from the platform before Kodi did.
 */
struct WebKey
{
  int code{0}; //!< the platform's code of the key, tells the keys apart
  XBMC_keysym keysym{}; //!< the key as Kodi knows it
  bool combination{false}; //!< pressed together with a modifier key
  bool text{false}; //!< a key of text entry, see CWebKeyRouter::TypesText()
};

/*!
 * A key of a remote control that Kodi sends to a page, see IWebBackend::SendKey().
 */
enum class WebRemoteKey
{
  LEFT,
  RIGHT,
  UP,
  DOWN,
  ENTER,
  BACK,
  PAGE_UP,
  PAGE_DOWN,
  DIGIT_0,
  DIGIT_1,
  DIGIT_2,
  DIGIT_3,
  DIGIT_4,
  DIGIT_5,
  DIGIT_6,
  DIGIT_7,
  DIGIT_8,
  DIGIT_9,
  RED,
  GREEN,
  YELLOW,
  BLUE,
  PLAY,
  PAUSE,
  PLAY_PAUSE,
  STOP,
  FAST_FORWARD,
  REWIND,
  NEXT,
  PREVIOUS,
  CHANNEL_UP,
  CHANNEL_DOWN,
  INFO,
};

/*!
 * What the media elements of a view's page hold, over all its frames.
 */
struct WebMediaState
{
  bool video{false}; //!< some media show pictures
  bool audio{false}; //!< some media have sound
  bool playing{false}; //!< some media play

  bool operator==(const WebMediaState&) const = default;
};

//! The page's media hold sound and no pictures.
inline bool HoldsOnlySound(const WebMediaState& state)
{
  return state.audio && !state.video;
}

/*!
 * A key system for encrypted media that the document of a view can use, named as
 * inputstream.adaptive names it, such as "com.widevine.alpha".
 */
struct WebKeySystem
{
  std::string name;
  //! The strongest robustness the engine offers of those Kodi asks for, as the key system names
  //! it; empty where Kodi asks for none or the engine offers none of them.
  std::string robustness;

  bool operator==(const WebKeySystem&) const = default;
};

/*!
 * Who gets a key event a view got from the platform before Kodi did.
 */
enum class WebKeyTarget
{
  PAGE, //!< the page gets the event
  KODI, //!< the backend hands the event to Kodi's input
  NONE, //!< nobody, or the owner dealt with it
  HOLD, //!< keep the event, report the key as held if it is still down after the hold time
};

} // namespace KODI::WEB
