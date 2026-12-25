/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRGUIHbbTVBridge.h"

#include "CompileInfo.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationVolumeHandling.h"
#include "filesystem/CurlFile.h"
#include "filesystem/File.h"
#include "guilib/GUIKeyboardFactory.h"
#include "input/actions/Action.h"
#include "language/LangInfo.h"
#include "language/Language.h"
#include "language/Territory.h"
#include "messaging/ApplicationMessenger.h"
#include "pvr/PVRManager.h"
#include "pvr/PVRPlaybackState.h"
#include "pvr/channels/PVRChannel.h"
#include "pvr/channels/PVRChannelGroup.h"
#include "pvr/channels/PVRChannelGroupMember.h"
#include "pvr/channels/PVRChannelGroupsContainer.h"
#include "pvr/guilib/PVRGUIActionsPlayback.h"
#include "pvr/hbbtv/PVRHbbTV.h"
#include "pvr/hbbtv/PVRHbbTVKeys.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/HttpHeader.h"
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/RandomToken.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/geometry/GeometryTransforms.h"
#include "web/WebInputLimits.h"
#include "web/WebKeySystems.h"
#include "web/WebLayers.h"
#include "web/WebRemoteKeys.h"
#include "web/WebViewManager.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

using namespace PVR;
using namespace KODI::WEB;
using KODI::LANGUAGE::CLanguage;
using KODI::LANGUAGE::CTerritory;
using KODI::VIDEO::GEOMETRY::FitAspect;

namespace
{
// OIPF key set bits (hbbtv.objects.keyset).
constexpr int KEYSET_RED = 0x1;
constexpr int KEYSET_GREEN = 0x2;
constexpr int KEYSET_YELLOW = 0x4;
constexpr int KEYSET_BLUE = 0x8;
constexpr int KEYSET_NAVIGATION = 0x10;
constexpr int KEYSET_VCR = 0x20;
constexpr int KEYSET_NUMERIC = 0x100;
constexpr int KEYSET_MAXIMUM = 0x7FF;

// OIPF component types (hbbtv.objects.videobroadcast).
constexpr int COMPONENT_TYPE_VIDEO = 0;
constexpr int COMPONENT_TYPE_AUDIO = 1;
constexpr int COMPONENT_TYPE_SUBTITLE = 2;
constexpr int COMPONENT_TYPE_ALL = -1;
constexpr int ASPECT_RATIO_4_3 = 0;
constexpr int ASPECT_RATIO_16_9 = 1;

// Negative channel change result means success in the polyfill.
constexpr int CHANNEL_CHANGE_OK = -1;
constexpr int CHANNEL_STATUS_UNKNOWN_CHANNEL = 5;
// OIPF channel status reported through the ChannelStatusChanged event.
constexpr int CHANNEL_STATUS_PRESENTING = -3;

// DRM systems as DVB CA_System_IDs name them (ETSI TS 102 796 annex B.1), and their OIPF status.
constexpr const char* DRM_SYSTEM_ID_WIDEVINE = "urn:dvb:casystemid:19156";
constexpr const char* DRM_SYSTEM_ID_PLAYREADY = "urn:dvb:casystemid:19219";
constexpr int DRM_STATUS_READY = 0;
constexpr int DRM_STATUS_UNKNOWN = 1;

// HbbTV applications address the video in a 1280x720 plane.
constexpr float APP_PLANE_WIDTH = 1280.0f;
constexpr float APP_PLANE_HEIGHT = 720.0f;

constexpr const char* POLYFILL_DIR = "special://xbmc/system/hbbtv/";

// The message of window.prompt() the polyfill sends its requests with.
constexpr const char* BRIDGE_PROMPT = "__orb_bridge__";
inline constexpr std::size_t MAX_BRIDGE_REQUEST_DEPTH = 2;

// The polyfill's internal player page, see PlayerPage().
constexpr const char* ORB_SCHEME = "orb";
constexpr const char* ORB_PLAYER = "player";
const std::string ORB_PLAYER_BASE_PREFIX = std::string(ORB_SCHEME) + "://" + ORB_PLAYER + "?base=";

// Accept header for requests of application documents.
constexpr const char* ACCEPT_HEADER =
    "application/vnd.hbbtv.xhtml+xml,application/xhtml+xml,text/html;q=0.9,*/*;q=0.8";

constexpr const char* HIDE_SCROLL_BARS_SCRIPT =
    "(function(){const style=document.createElement('style');"
    "style.textContent='::-webkit-scrollbar{display:none}';"
    "document.documentElement.appendChild(style);})();";

CWebViewManager& Views()
{
  return *CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>();
}

// A file of the polyfill, empty if it cannot be loaded.
std::string LoadPolyfillFile(const std::string& name)
{
  std::vector<uint8_t> content;
  if (XFILE::CFile().LoadFile(POLYFILL_DIR + name, content) <= 0)
  {
    CLog::Log(LOGERROR, "HbbTV bridge: cannot load '{}{}'", POLYFILL_DIR, name);
    return {};
  }
  return std::string(content.begin(), content.end());
}

struct Polyfill
{
  std::string script = LoadPolyfillFile("hbbtv.js");
  std::string playerPage = LoadPolyfillFile("playerpage.html");
  std::string iframeScript = LoadPolyfillFile("iframe.js");
  std::string dashScript = LoadPolyfillFile("dash.all.min.js");
};

// The files are read once, by the first engine thread that needs them.
const Polyfill& GetPolyfill()
{
  static const Polyfill polyfill;
  return polyfill;
}

std::string OriginOf(const std::string& url)
{
  const CURL parsed(url);
  if (parsed.GetHostName().empty())
    return {};

  std::string origin = parsed.GetProtocol() + "://" + parsed.GetHostName();
  if (parsed.HasPort())
    origin += StringUtils::Format(":{}", parsed.GetPort());
  return origin;
}

std::string Quoted(const std::string& text)
{
  std::string quoted;
  CJSONVariantWriter::Write(CVariant{text}, quoted, true);
  return quoted;
}

// Script that tells the polyfill which application the document at the given URL belongs to, and
// the secret its requests carry, none if empty.
std::string TokenScript(const std::string& url, const std::string& secret)
{
  CVariant token(CVariant::VariantTypeObject);
  token["appId"] = 1;
  token["uri"] = url;
  token["origin"] = OriginOf(url);
  if (!secret.empty())
    token["secret"] = secret;
  std::string json;
  CJSONVariantWriter::Write(token, json, true);
  return "document.token=" + json + ";\n";
}

// Script that delivers a bridge event with the given properties to the polyfill.
std::string EventScript(const std::string& type, const CVariant& properties)
{
  std::string json;
  CJSONVariantWriter::Write(properties, json, true);
  return StringUtils::Format("document.dispatchBridgeEvent('{}',{})", type, json);
}

// Script that cuts a hole for the broadcast video out of the page, in 1280x720 plane
// coordinates. A zero size removes the hole. The clip sits on the body: WebKit paints
// some pages (RTL Digitaltext) black with a clip-path on the root element.
std::string VideoHoleScript(float x, float y, float width, float height)
{
  if (width <= 0.0f || height <= 0.0f)
    return "if(document.body)document.body.style.clipPath='';"
           "document.documentElement.style.backgroundColor=''";

  const long left = std::lround(x);
  const long top = std::lround(y);
  const long right = std::lround(x + width);
  const long bottom = std::lround(y + height);
  // A transparent root background would let the body background propagate to the canvas,
  // which the clip does not cover. A nearly invisible own background keeps it in the body.
  // Polygon coordinates are relative to the body box, which may be inset by its margin.
  return StringUtils::Format(
      "(function(){{var b=document.body;if(!b)return;var r=b.getBoundingClientRect();"
      "var l={}-r.left,t={}-r.top,rt={}-r.left,bt={}-r.top;"
      "b.style.clipPath='polygon(evenodd,-9999px -9999px,9999px -9999px,9999px 9999px,"
      "-9999px 9999px,-9999px -9999px,'+l+'px '+t+'px,'+l+'px '+bt+'px,'+rt+'px '+bt+'px,'"
      "+rt+'px '+t+'px,'+l+'px '+t+'px)';"
      "document.documentElement.style.backgroundColor='rgba(0,0,0,0.004)'}})()",
      left, top, right, bottom);
}

// Script that puts the text into the focused input field of the page.
std::string TextInputScript(const std::string& text)
{
  std::string quoted;
  CJSONVariantWriter::Write(CVariant{text}, quoted, true);
  return StringUtils::Format(
      "(function(){{var e=document.activeElement;if(!e)return;"
      "var t=e.tagName.toLowerCase();if(t==='input'||t==='textarea'){{e.value={};"
      "e.dispatchEvent(new Event('input'));e.dispatchEvent(new Event('change'));}}}})()",
      quoted);
}

// Runs on the GUI thread for the application running then.
void ShowKeyboard(void*)
{
  if (const auto application = CServiceBroker::GetPVRManager().Get<CPVRHbbTV>().GetApplication())
    application->ShowKeyboard();
}

KODI::MESSAGING::ThreadMessageCallback s_showKeyboard{ShowKeyboard, nullptr};

// Resolves dvb://current.ait/<orgId>.<appId>[?query] against the signalled applications.
// Any other URL is returned unchanged. Empty if the application is not signalled.
std::string ResolveApplicationUrl(const std::string& url)
{
  static const std::string prefix = "dvb://current.ait/";
  if (!StringUtils::StartsWith(url, prefix))
    return url;

  std::string ids = url.substr(prefix.size());
  std::string query;
  const size_t queryPos = ids.find('?');
  if (queryPos != std::string::npos)
  {
    query = ids.substr(queryPos + 1);
    ids.resize(queryPos);
  }

  unsigned int orgId = 0;
  unsigned int appId = 0;
  if (std::sscanf(ids.c_str(), "%x.%x", &orgId, &appId) != 2)
    return {};

  for (const auto& app : CServiceBroker::GetPVRManager().Get<CPVRHbbTV>().GetApplications())
  {
    if (app.organisationId != orgId || app.applicationId != appId || app.url.empty())
      continue;
    if (query.empty())
      return app.url;
    return app.url + (app.url.find('?') == std::string::npos ? "?" : "&") + query;
  }
  return {};
}

CVariant EmptyArray()
{
  return CVariant(CVariant::VariantTypeArray);
}

CVariant ChannelToVariant(const std::shared_ptr<CPVRChannelGroupMember>& member)
{
  CVariant c(CVariant::VariantTypeObject);
  if (!member)
  {
    c["valid"] = false;
    return c;
  }

  const auto channel = member->Channel();
  c["valid"] = true;
  c["channelType"] = 0; // TV
  c["idType"] = 10; // DVB-C; Kodi does not know the delivery system
  c["ccid"] = StringUtils::Format("ccid:{}.{}", channel->ClientID(), channel->UniqueID());
  c["onid"] = 0;
  c["tsid"] = 0;
  c["sid"] = channel->UniqueID();
  c["name"] = channel->ChannelName();
  c["majorChannel"] = member->ChannelNumber().GetChannelNumber();
  c["hidden"] = channel->IsHidden();
  c["sourceID"] = 0;
  c["ipBroadcastID"] = "";
  return c;
}

CVariant ComponentToVariant(int type, int index, const StreamInfo& info, bool active)
{
  CVariant c(CVariant::VariantTypeObject);
  c["id"] = StringUtils::Format("{}:{}", type, index);
  c["type"] = type;
  c["componentTag"] = index;
  c["pid"] = 0;
  c["encoding"] = info.codecName;
  c["encrypted"] = false;
  c["active"] = active;
  c["hidden"] = false;
  c["language"] = info.language.AsIso6392T();
  return c;
}

// The streams of the playing channel as Kodi's player sees them. Applications read audio
// and subtitle tracks from here, e.g. to offer subtitles.
CVariant Components(int type)
{
  CVariant result(CVariant::VariantTypeArray);
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();

  if (type == COMPONENT_TYPE_ALL || type == COMPONENT_TYPE_VIDEO)
  {
    for (int i = 0; i < player->GetVideoStreamCount(); ++i)
    {
      VideoStreamInfo info;
      player->GetVideoStreamInfo(i, info);
      CVariant c = ComponentToVariant(COMPONENT_TYPE_VIDEO, i, info, i == player->GetVideoStream());
      c["aspectRatio"] = info.videoAspectRatio > 1.5f ? ASPECT_RATIO_16_9 : ASPECT_RATIO_4_3;
      result.push_back(c);
    }
  }
  if (type == COMPONENT_TYPE_ALL || type == COMPONENT_TYPE_AUDIO)
  {
    for (int i = 0; i < player->GetAudioStreamCount(); ++i)
    {
      AudioStreamInfo info;
      player->GetAudioStreamInfo(i, info);
      CVariant c = ComponentToVariant(COMPONENT_TYPE_AUDIO, i, info, i == player->GetAudioStream());
      c["audioDescription"] = (info.flags & StreamFlags::FLAG_VISUAL_IMPAIRED) != 0;
      c["audioChannels"] = info.channels;
      result.push_back(c);
    }
  }
  if (type == COMPONENT_TYPE_ALL || type == COMPONENT_TYPE_SUBTITLE)
  {
    const bool visible = player->GetSubtitleVisible();
    for (int i = 0; i < player->GetSubtitleCount(); ++i)
    {
      SubtitleStreamInfo info;
      player->GetSubtitleStreamInfo(i, info);
      CVariant c = ComponentToVariant(COMPONENT_TYPE_SUBTITLE, i, info,
                                      visible && i == player->GetSubtitle());
      c["hearingImpaired"] = (info.flags & StreamFlags::FLAG_HEARING_IMPAIRED) != 0;
      c["label"] = info.name;
      result.push_back(c);
    }
  }
  return result;
}

std::vector<std::shared_ptr<CPVRChannelGroupMember>> AllTVChannels()
{
  const auto group = CServiceBroker::GetPVRManager().ChannelGroups()->GetGroupAllTV();
  if (!group)
    return {};
  return group->GetMembers(CPVRChannelGroup::Include::ONLY_VISIBLE);
}

std::shared_ptr<CPVRChannelGroupMember> FindByCcid(const std::string& ccid)
{
  int clientId = 0;
  int uid = 0;
  if (std::sscanf(ccid.c_str(), "ccid:%d.%d", &clientId, &uid) != 2)
    return {};

  for (const auto& member : AllTVChannels())
  {
    const auto channel = member->Channel();
    if (channel->ClientID() == clientId && channel->UniqueID() == uid)
      return member;
  }
  return {};
}

// ORB takes a refused current channel for a broadcast-independent application
bool IsCurrentChannelRequest(const std::string& method)
{
  return method == "Broadcast.getCurrentChannel" || method == "Broadcast.getCurrentChannelForEvent";
}

bool IsPlayingChannel(const CPVRChannelGroupMember& member)
{
  const auto playing =
      CServiceBroker::GetPVRManager().PlaybackState()->GetPlayingChannelGroupMember();
  return playing && playing->Channel()->ClientID() == member.Channel()->ClientID() &&
         playing->Channel()->UniqueID() == member.Channel()->UniqueID();
}

// Clear Key is no DRM system (ETSI TS 102 796 annex B.3), and key systems without a DVB CA_System_ID
// stay unnamed.
std::vector<std::string> DrmSystemIdsOf(const std::vector<WebKeySystem>& keySystems)
{
  std::vector<std::string> ids;
  for (const WebKeySystem& keySystem : keySystems)
  {
    if (keySystem.name == KEY_SYSTEM_WIDEVINE)
      ids.emplace_back(DRM_SYSTEM_ID_WIDEVINE);
    else if (keySystem.name == KEY_SYSTEM_PLAYREADY)
      ids.emplace_back(DRM_SYSTEM_ID_PLAYREADY);
  }
  return ids;
}

CVariant DrmSystemStatus(const std::string& id, int status)
{
  CVariant system(CVariant::VariantTypeObject);
  system["DRMSystem"] = id;
  system["DRMSystemIDs"] = EmptyArray();
  system["DRMSystemIDs"].push_back(id);
  system["status"] = status;
  return system;
}

// "+DRM" says that the XML capabilities have a <drm> element (ETSI TS 102 796 table 13).
CVariant Capabilities(bool drm)
{
  CVariant c(CVariant::VariantTypeObject);
  c["optionStrings"] = EmptyArray();
  if (drm)
    c["optionStrings"].push_back("+DRM");
  c["profileNameFragments"] = EmptyArray();
  c["profileNameFragments"].push_back("+TRICKMODE");
  c["parentalSchemes"] = EmptyArray();
  c["graphicsLevels"] = EmptyArray();
  c["broadcastUrns"] = EmptyArray();
  c["displaySizeWidth"] = "";
  c["displaySizeHeight"] = "";
  c["displaySizeMeasurementType"] = "";
  c["audioOutputFormat"] = "";
  c["passThroughStatus"] = false;
  c["html5MediaVariableRateMin"] = "";
  c["html5MediaVariableRateMax"] = "";
  c["jsonRpcServerUrl"] = "";
  c["jsonRpcServerVersion"] = "";
  return c;
}

CVariant LocalSystem()
{
  CVariant c(CVariant::VariantTypeObject);
  c["vendorName"] = "Kodi";
  c["modelName"] = "Kodi";
  c["softwareVersion"] = "22.0";
  c["hardwareVersion"] = "1";
  c["serialNumber"] = "0";
  return c;
}

// Calls that always get the same answer. A null value means "void" (no result member).
const std::map<std::string, CVariant>& StaticResults()
{
  static const std::map<std::string, CVariant> results = {
      {"Broadcast.setChannelToTriplet", 0},
      {"Broadcast.setChannelToDsd", 0},
      {"Broadcast.getProgrammes", EmptyArray()},
      {"Broadcast.getPrivateAudioComponent", CVariant()},
      {"Broadcast.getPrivateVideoComponent", CVariant()},
      {"Broadcast.overrideComponentSelection", CVariant()},
      {"Broadcast.restoreComponentSelection", CVariant()},
      {"Broadcast.startSearch", false},
      {"Broadcast.abortSearch", false},
      {"Broadcast.addStreamEventListener", -1},
      {"Broadcast.removeStreamEventListener", CVariant()},
      {"Programme.getParentalRating", CVariant()},
      {"Programme.getSIDescriptors", EmptyArray()},
      {"Manager.getFreeMem", 256 * 1024 * 1024},
      {"Manager.getOtherKeyValues", EmptyArray()},
      {"Manager.getKeyMaximumValue", KEYSET_MAXIMUM},
      {"Manager.getKeyMaximumOtherKeys", 0},
      {"Manager.getKeyIcon", ""},
      {"Manager.getApplicationScheme", ""},
      {"Manager.getApplicationHowRelatedHref", ""},
      {"ParentalControl.getRatingSchemes", EmptyArray()},
      {"ParentalControl.getThreshold", CVariant()},
      {"ParentalControl.isRatingBlocked", false},
      {"ParentalControl.getPINLength", 4},
      {"ParentalControl.verifyPIN", false},
      {"ParentalControl.requestApproval", false},
      {"Configuration.getAudioProfiles", EmptyArray()},
      {"Configuration.getVideoProfiles", EmptyArray()},
      {"Configuration.getVideoDisplayFormats", EmptyArray()},
      {"Configuration.getExtraSDVideoDecodes", 0},
      {"Configuration.getExtraHDVideoDecodes", 0},
      {"Configuration.getExtraUHDVideoDecodes", 0},
      {"Configuration.getBroadbandCapabilities", EmptyArray()},
      {"Configuration.getBroadcastCapabilities", EmptyArray()},
      {"Configuration.getLocalSystem", LocalSystem()},
      {"Configuration.getSubtitlesEnabled", false},
      {"Configuration.getAudioDescriptionEnabled", false},
      {"Configuration.getCleanAudioEnabled", false},
      {"Configuration.getDttNetworkIds", EmptyArray()},
      {"Configuration.getDeviceId", ""},
      {"Configuration.requestAccessToDistinctiveIdentifier", false},
      {"Drm.sendDRMMessage", ""},
      {"Drm.canPlayContent", false},
      {"Drm.canRecordContent", false},
      {"Drm.setActiveDRM", false},
      {"Network.resolveHostAddress", ""},
  };
  return results;
}

// The OIPF key set the given HbbTV VK_* code belongs to, 0 for none.
int KeySetOf(int virtualKey)
{
  switch (virtualKey)
  {
    case HBBTV::KEYCODE_RED:
      return KEYSET_RED;
    case HBBTV::KEYCODE_GREEN:
      return KEYSET_GREEN;
    case HBBTV::KEYCODE_YELLOW:
      return KEYSET_YELLOW;
    case HBBTV::KEYCODE_BLUE:
      return KEYSET_BLUE;
    case HBBTV::KEYCODE_ENTER:
    case HBBTV::KEYCODE_LEFT:
    case HBBTV::KEYCODE_UP:
    case HBBTV::KEYCODE_RIGHT:
    case HBBTV::KEYCODE_DOWN:
    case HBBTV::KEYCODE_BACK:
      return KEYSET_NAVIGATION;
    case HBBTV::KEYCODE_PAUSE:
    case HBBTV::KEYCODE_PLAY_PAUSE:
    case HBBTV::KEYCODE_REWIND:
    case HBBTV::KEYCODE_STOP:
    case HBBTV::KEYCODE_PLAY:
    case HBBTV::KEYCODE_FAST_FWD:
      return KEYSET_VCR;
    default:
      return virtualKey >= '0' && virtualKey <= '9' ? KEYSET_NUMERIC : 0;
  }
}

// Script that dispatches a key event with the given HbbTV VK_* code to the focused element.
std::string KeyEventScript(int virtualKey, const std::string& type)
{
  // Constructed KeyboardEvents ignore keyCode, so define it. The polyfill's KeyEvent
  // handler translates events without a 'code' into the proper HbbTV key.
  return StringUtils::Format("(function(){{var t=document.activeElement||document;"
                             "var e=new KeyboardEvent('{}',{{bubbles:true,cancelable:true}});"
                             "Object.defineProperty(e,'keyCode',{{value:{}}});"
                             "Object.defineProperty(e,'which',{{value:{}}});"
                             "t.dispatchEvent(e);}})()",
                             type, virtualKey, virtualKey);
}

// The engine's product token for a user agent, waiting for the engine to report it where the
// backend does not know it yet; cancelled by the PVR manager, which ends the applications
std::string EngineProduct()
{
  std::string product = Views().GetEngineProduct();
  if (!product.empty())
    return product;

  Views().AwaitEngine(CServiceBroker::GetPVRManager().GetStopEvent());
  return Views().GetEngineProduct();
}

// User-Agent for the application's requests, ending with the given browser engine product.
std::string UserAgent(const std::string& engine, bool drm)
{
  // HbbTV token: (capabilities;vendor;model;software version;hardware version;family)
  return StringUtils::Format("HbbTV/1.6.1 ({};{};{};{};;) Mozilla/5.0 (Linux; SmartTV) {}",
                             drm ? "+DRM" : "", CCompileInfo::GetAppName(), CSysInfo::GetOsName(),
                             CSysInfo::GetVersionShort(), engine);
}

// Fetches an application document with Kodi's HTTP client, as XHTML for the HbbTV type, which
// web views refuse. The cookies are the value of the Cookie header, empty for none.
std::optional<WebDocument> FetchDocument(const std::string& url,
                                         const std::string& userAgent,
                                         const std::string& cookies)
{
  XFILE::CCurlFile file;
  file.SetUserAgent(userAgent);
  file.SetRequestHeader("Accept", ACCEPT_HEADER);
  if (!cookies.empty())
    file.SetCookie(cookies);

  WebDocument document;
  if (!file.Open(CPVRGUIHbbTVApplication::DocumentUrl(url)) || !file.ReadData(document.body))
  {
    CLog::Log(LOGERROR, "HbbTV bridge: fetching a document failed");
    return {};
  }

  const CHttpHeader& header = file.GetHttpHeader();
  document.url = file.GetURL();
  document.setCookies = header.GetValues("set-cookie");
  document.mimeType = header.GetMimeType();
  document.charset = header.GetCharset();
  if (document.mimeType.empty())
    document.mimeType = "text/html";
  else if (document.mimeType == "application/vnd.hbbtv.xhtml+xml")
    document.mimeType = "application/xhtml+xml";
  if (document.charset.empty())
    document.charset = "UTF-8";
  return document;
}

// The polyfill for the document at the given URL, to run before the scripts of the document, with
// its player page at the URL the engine loads it from. Empty if the polyfill is not available.
std::string PolyfillScript(const std::string& url,
                           const std::string& playerUrl,
                           const std::string& secret)
{
  const Polyfill& polyfill = GetPolyfill();
  if (polyfill.script.empty())
    return {};

  return TokenScript(url, secret) + "document.kodiPlayerUrl=" + Quoted(playerUrl) + ";\n" +
         polyfill.script;
}

// The polyfill's internal player page (orb://player) for the given URL. The polyfill loads
// broadband media in an iframe with this page, which hosts the actual video element. The page gets
// the secret only together with the origin of the main document that is to embed it, and neither
// while no main document is known. Empty if the polyfill is not available.
std::string PlayerPage(const std::string& url,
                       const std::string& secret,
                       const std::string& parentOrigin)
{
  const Polyfill& polyfill = GetPolyfill();
  if (polyfill.playerPage.empty() || polyfill.iframeScript.empty() || polyfill.dashScript.empty())
    return {};

  std::string token = TokenScript(url, parentOrigin.empty() ? std::string() : secret);
  if (!parentOrigin.empty())
    token += "document.kodiParentOrigin=" + Quoted(parentOrigin) + ";\n";

  // Like ORB on Android: token and media manager scripts go right after <head>.
  std::string page = polyfill.playerPage;
  StringUtils::Replace(page, "<head>",
                       "<head><script>//<![CDATA[\n" + token + polyfill.iframeScript + "\n" +
                           polyfill.dashScript + "\n//]]></script>");
  return page;
}
} // unnamed namespace

CPVRGUIHbbTVApplication::CPVRGUIHbbTVApplication(std::string url,
                                                 bool encryptedMedia,
                                                 std::vector<WebKeySystem> keySystems,
                                                 BroadcastPresenter presentBroadcast,
                                                 BroadcastView broadcastView)
  : m_url(std::move(url)),
    m_secret(KODI::UTILITY::RandomToken()),
    m_presentBroadcast(std::move(presentBroadcast)),
    m_broadcastView(std::move(broadcastView)),
    m_encryptedMedia(encryptedMedia),
    m_drmInUserAgent(encryptedMedia && !DrmSystemIdsOf(keySystems).empty()),
    m_planeWidth(APP_PLANE_WIDTH),
    m_planeHeight(APP_PLANE_HEIGHT),
    m_keyPolicy(*this),
    m_keyRouter(m_keyPolicy),
    m_keySystems(std::move(keySystems))
{
}

WebViewSetup CPVRGUIHbbTVApplication::Setup(const std::string& storageProfile,
                                            const WebViewSetup& webApp)
{
  const bool viewport = webApp.viewportWidth > 0 && webApp.viewportHeight > 0;
  bool drmInUserAgent = false;

  WebViewSetup setup;
  {
    std::unique_lock lock(m_critSection);
    m_encryptedMedia = m_encryptedMedia && webApp.encryptedMedia;
    m_drmInUserAgent = m_drmInUserAgent && m_encryptedMedia;
    setup.encryptedMedia = m_encryptedMedia;
    drmInUserAgent = m_drmInUserAgent;
  }
  setup.storageProfile = storageProfile;
  setup.userAgent =
      webApp.userAgent.empty() ? UserAgent(EngineProduct(), drmInUserAgent) : webApp.userAgent;
  setup.loadHeaders.emplace_back("Accept", ACCEPT_HEADER);
  setup.viewportWidth =
      viewport ? webApp.viewportWidth : static_cast<unsigned int>(APP_PLANE_WIDTH);
  setup.viewportHeight =
      viewport ? webApp.viewportHeight : static_cast<unsigned int>(APP_PLANE_HEIGHT);
  setup.documentStartScripts.push_back({HIDE_SCROLL_BARS_SCRIPT, true});
  if (std::string polyfill =
          PolyfillScript(m_url, Views().GetOwnedSchemeUrl(ORB_SCHEME, ORB_PLAYER), m_secret);
      !polyfill.empty())
    setup.documentStartScripts.push_back({std::move(polyfill), false});
  setup.documentStartScripts.insert(setup.documentStartScripts.end(),
                                    webApp.documentStartScripts.begin(),
                                    webApp.documentStartScripts.end());
  setup.contentFilters = webApp.contentFilters;
  setup.contentFilterLists = webApp.contentFilterLists;
  setup.transparent = true;
  setup.pageRequestPrompt = BRIDGE_PROMPT;
  setup.ownedSchemes.emplace_back(ORB_SCHEME);
  setup.documentRequests = true;
  setup.softwareVideoDecoding = webApp.softwareVideoDecoding;
  setup.uplink = webApp.uplink;

  std::unique_lock lock(m_critSection);
  m_userAgent = setup.userAgent;
  m_planeWidth = static_cast<float>(setup.viewportWidth);
  m_planeHeight = static_cast<float>(setup.viewportHeight);
  return setup;
}

WebViewId CPVRGUIHbbTVApplication::View() const
{
  std::unique_lock lock(m_critSection);
  return m_view;
}

std::optional<std::vector<WebKeySystem>> CPVRGUIHbbTVApplication::ReportedKeySystems() const
{
  std::unique_lock lock(m_critSection);
  if (!m_keySystemsReported)
    return {};
  return m_keySystems;
}

std::vector<std::string> CPVRGUIHbbTVApplication::DrmSystemIds() const
{
  std::unique_lock lock(m_critSection);
  if (!m_encryptedMedia)
    return {};
  return DrmSystemIdsOf(m_keySystems);
}

void CPVRGUIHbbTVApplication::OnViewKeySystems(WebViewId view,
                                               const std::vector<WebKeySystem>& keySystems)
{
  const std::vector<std::string> before = DrmSystemIds();
  {
    std::unique_lock lock(m_critSection);
    m_keySystems = keySystems;
    m_keySystemsReported = true;
  }
  const std::vector<std::string> after = DrmSystemIds();

  for (const std::string& id : before)
  {
    if (std::ranges::find(after, id) == after.end())
      RunScript(EventScript("DRMSystemStatusChange", DrmSystemStatus(id, DRM_STATUS_UNKNOWN)));
  }
  for (const std::string& id : after)
  {
    if (std::ranges::find(before, id) == before.end())
      RunScript(EventScript("DRMSystemStatusChange", DrmSystemStatus(id, DRM_STATUS_READY)));
  }
}

void CPVRGUIHbbTVApplication::RunScript(const std::string& script) const
{
  if (const WebViewId view = View(); view != INVALID_WEB_VIEW)
    Views().RunScript(view, script);
}

// Tell the application that the broadcast of the playing channel is presented. The
// polyfill keeps the video/broadcast object in the connecting state until it hears this.
void CPVRGUIHbbTVApplication::NotifyBroadcastPresenting() const
{
  const auto member =
      CServiceBroker::GetPVRManager().PlaybackState()->GetPlayingChannelGroupMember();
  if (!member)
    return;

  CVariant event(CVariant::VariantTypeObject);
  event["onetId"] = 0;
  event["transId"] = 0;
  event["servId"] = member->Channel()->UniqueID();
  event["statusCode"] = CHANNEL_STATUS_PRESENTING;
  event["permanentError"] = false;
  RunScript(EventScript("ChannelStatusChanged", event));
}

void CPVRGUIHbbTVApplication::PresentBroadcast(const CRect& window, bool released)
{
  CServiceBroker::GetWinSystem()->GetGfxContext().SetPlacedVideoWindow(window);
  CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->SetDecodersReleased(
      released);
}

CPVRGUIHbbTVApplication::BroadcastPicture CPVRGUIHbbTVApplication::PlayingBroadcast()
{
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return {appPlayer->GetVideoSettings(), appPlayer->GetRenderAspectRatio()};
}

CRect CPVRGUIHbbTVApplication::PageRect(const CVideoSettings& videoSettings)
{
  float planeWidth;
  float planeHeight;
  bool changed;
  {
    std::unique_lock lock(m_critSection);
    planeWidth = m_planeWidth;
    planeHeight = m_planeHeight;
    changed = !m_geometrySettings || *m_geometrySettings != videoSettings;
    if (changed)
      m_geometrySettings = videoSettings;
  }
  if (changed)
  {
    m_pageGeometry.SetVideoSettings(videoSettings);
    m_pageGeometry.SetViewMode(videoSettings.m_ViewMode);
  }
  return m_pageGeometry.GetPageRect(static_cast<unsigned int>(planeWidth),
                                    static_cast<unsigned int>(planeHeight));
}

void CPVRGUIHbbTVApplication::ApplyBroadcastPresentation()
{
  if (!HasBroadcast())
    return;

  const BroadcastPicture broadcast = m_broadcastView();
  const CRect page = PageRect(broadcast.videoSettings);
  CRect window;
  bool released = false;
  {
    std::unique_lock lock(m_critSection);
    if (m_shown)
    {
      const CSize plane(m_planeWidth, m_planeHeight);
      const CRect object = FitAspect(broadcast.aspect, m_videoRect);
      window = PlaceWebLayers(page, plane, object, broadcast.aspect).video;
    }
    m_presentedPage = m_shown ? page : CRect();
    m_presentedAspect = broadcast.aspect;
    released = m_presentationSuspended || m_videoLayerHeld || m_serviceDeselected;
  }
  m_presentBroadcast(window, released);
}

void CPVRGUIHbbTVApplication::OfferVideoLayer(bool offered) const
{
  if (const WebViewId view = View(); view != INVALID_WEB_VIEW)
    Views().OfferVideoLayer(view, offered);
}

void CPVRGUIHbbTVApplication::OnViewVideoLayer(WebViewId view, bool held)
{
  {
    std::unique_lock lock(m_critSection);
    m_videoLayerHeld = held;
  }
  if (!held)
    ApplyBroadcastPresentation();
}

void CPVRGUIHbbTVApplication::SetVideoRectangle(float x, float y, float width, float height)
{
  bool fullScreen;
  {
    std::unique_lock lock(m_critSection);
    fullScreen = x == 0.0f && y == 0.0f && width == m_planeWidth && height == m_planeHeight;
    m_videoRect = fullScreen ? CRect() : CRect(x, y, x + width, y + height);
  }
  CLog::Log(LOGDEBUG, "HbbTV bridge: broadcast video {}", fullScreen ? "in full screen" : "scaled");
  ApplyBroadcastPresentation();

  // A scaled video sits behind page content; cut it free. Full screen video is overlaid
  // by the page as a whole, so no hole is needed there.
  if (fullScreen || x < 0.0f || y < 0.0f)
    RunScript(VideoHoleScript(0.0f, 0.0f, 0.0f, 0.0f));
  else
    RunScript(VideoHoleScript(x, y, width, height));
}

// The broadcast releases its decoders before the application's media is offered Kodi's video
// layer, and takes them back once that media left the layer, so that the two never share it.
void CPVRGUIHbbTVApplication::SetPresentationSuspended(bool suspended)
{
  CLog::Log(LOGDEBUG, "HbbTV bridge: broadcast presentation {}",
            suspended ? "suspended" : "resumed");
  bool deselected = false;
  {
    std::unique_lock lock(m_critSection);
    m_presentationSuspended = suspended;
    deselected = m_serviceDeselected;
  }
  if (suspended)
  {
    ApplyBroadcastPresentation();
    OfferVideoLayer(true);
    return;
  }

  OfferVideoLayer(false);
  ApplyBroadcastPresentation();
  if (!deselected)
    NotifyBroadcastPresenting();
}

void CPVRGUIHbbTVApplication::DeselectService()
{
  CLog::Log(LOGDEBUG, "HbbTV bridge: the application leaves the broadcast service");
  {
    std::unique_lock lock(m_critSection);
    m_serviceDeselected = true;
  }
  ApplyBroadcastPresentation();
}

bool CPVRGUIHbbTVApplication::SelectServiceAgain(bool present)
{
  bool suspended = false;
  {
    std::unique_lock lock(m_critSection);
    if (!m_serviceDeselected)
      return false;
    m_serviceDeselected = false;
    suspended = m_presentationSuspended;
  }
  CLog::Log(LOGDEBUG, "HbbTV bridge: the application selects the broadcast service again");
  // The polyfill takes the selected channel as current on this event, ahead of its status.
  RunScript(EventScript("TransitionedToBroadcastRelated", CVariant(CVariant::VariantTypeObject)));
  if (!present)
    return true;

  ApplyBroadcastPresentation();
  if (!suspended)
    NotifyBroadcastPresenting();
  return true;
}

bool CPVRGUIHbbTVApplication::ServiceDeselected() const
{
  std::unique_lock lock(m_critSection);
  return m_serviceDeselected;
}

bool CPVRGUIHbbTVApplication::HandleMethod(const std::string& method,
                                           const CVariant& params,
                                           CVariant& result,
                                           bool& known)
{
  if (IsCurrentChannelRequest(method))
  {
    result = ChannelToVariant(
        CServiceBroker::GetPVRManager().PlaybackState()->GetPlayingChannelGroupMember());
    return true;
  }
  if (method == "Broadcast.getChannelList")
  {
    result = EmptyArray();
    for (const auto& member : AllTVChannels())
      result.push_back(ChannelToVariant(member));
    return true;
  }
  if (method == "Broadcast.setChannelToCcid")
  {
    const auto member = FindByCcid(params["ccid"].asString());
    if (!member)
      result = CHANNEL_STATUS_UNKNOWN_CHANNEL;
    else if (const bool playing = IsPlayingChannel(*member); SelectServiceAgain(playing) && playing)
      result = CHANNEL_CHANGE_OK;
    else if (CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().SwitchToChannel(
                 CFileItem(member)))
      result = CHANNEL_CHANGE_OK;
    else
      result = CHANNEL_STATUS_UNKNOWN_CHANNEL;
    return true;
  }
  if (method == "Broadcast.setChannelToNull")
  {
    DeselectService();
    result = CHANNEL_CHANGE_OK;
    return true;
  }
  if (method == "Broadcast.getComponents")
  {
    if (!HasBroadcast() || ServiceDeselected())
      result = EmptyArray();
    else
      result = Components(static_cast<int>(params["type"].asInteger(COMPONENT_TYPE_ALL)));
    return true;
  }
  if (method == "Broadcast.setVideoRectangle")
  {
    if (HasBroadcast())
      SetVideoRectangle(params["x"].asFloat(), params["y"].asFloat(), params["width"].asFloat(),
                        params["height"].asFloat());
    return false;
  }
  if (method == "Broadcast.setPresentationSuspended")
  {
    if (HasBroadcast())
      SetPresentationSuspended(params["presentationSuspended"].asBoolean());
    return false;
  }
  if (method == "Broadcast.getVolume" || method == "Broadcast.setVolume")
  {
    const auto appVolume =
        CServiceBroker::GetAppComponents().GetComponent<CApplicationVolumeHandling>();
    if (method == "Broadcast.setVolume")
    {
      appVolume->SetVolume(static_cast<float>(params["volume"].asInteger()));
      result = true;
    }
    else
      result = static_cast<int>(appVolume->GetVolumePercent());
    return true;
  }
  if (method == "Manager.createApplication")
  {
    const std::string url = ResolveApplicationUrl(params["url"].asString());
    if (url.empty())
    {
      CLog::Log(LOGWARNING, "HbbTV bridge: cannot resolve the application to create");
      result = false;
      return true;
    }
    {
      std::unique_lock lock(m_critSection);
      m_handover = true;
    }
    Views().LoadUrl(View(), url);
    result = true;
    return true;
  }
  if (method == "Manager.destroyApplication")
  {
    {
      std::unique_lock lock(m_critSection);
      if (m_handover)
      {
        // The application replaced itself by the one just created and now quits.
        CLog::Log(LOGDEBUG, "HbbTV bridge: application handed over, keeping the view");
        m_handover = false;
        return false;
      }
    }
    // The application quits, like after the exit key.
    CServiceBroker::GetPVRManager().Get<CPVRHbbTV>().CloseApplication();
    return false;
  }
  if (method == "Manager.showApplication" || method == "Manager.hideApplication")
  {
    const bool shown = method == "Manager.showApplication";
    {
      std::unique_lock lock(m_critSection);
      m_shown = shown;
    }
    Views().SetViewVisible(View(), shown);
    ApplyBroadcastPresentation();
    return false;
  }
  if (method == "Configuration.getCapabilities")
  {
    result = Capabilities(!DrmSystemIds().empty());
    return true;
  }
  if (method == "Drm.getSupportedDRMSystemIDs")
  {
    result = EmptyArray();
    for (const std::string& id : DrmSystemIds())
      result.push_back(DrmSystemStatus(id, DRM_STATUS_READY));
    return true;
  }
  if (method == "Manager.getKeyValues")
  {
    std::unique_lock lock(m_critSection);
    result = m_keySet;
    return true;
  }
  if (method == "Manager.setKeyValue")
  {
    std::unique_lock lock(m_critSection);
    // Applications pass undefined at times (RTL launch bar). Keep the current set then,
    // as TV sets do.
    if (params["value"].isInteger() || params["value"].isDouble())
      m_keySet = static_cast<int>(params["value"].asInteger()) & KEYSET_MAXIMUM;
    result = m_keySet;
    return true;
  }
  if (method == "SoftKeyboard.show")
  {
    std::unique_lock lock(m_critSection);
    // The request arrives on the browser's thread; the dialog must run on Kodi's GUI thread.
    if (!m_textInputActive)
    {
      m_textInputActive = true;
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1,
                                                 static_cast<void*>(&s_showKeyboard));
    }
    return false;
  }

  result = LocaleResult(method, CLanguage::GetInstance(),
                        CServiceBroker::GetResourcesComponent().GetLangInfo().GetRegionTerritory());
  if (!result.isNull())
    return true;

  const auto& statics = StaticResults();
  const auto it = statics.find(method);
  if (it == statics.end())
  {
    CLog::Log(LOGWARNING, "HbbTV bridge: unhandled method of {} characters", method.size());
    known = false;
    return false;
  }
  result = it->second;
  return !result.isNull();
}

// '|' in a page URL would be taken by the CURL parser as a protocol option separator
CURL CPVRGUIHbbTVApplication::DocumentUrl(const std::string& url)
{
  std::string encodedUrl = url;
  StringUtils::Replace(encodedUrl, "|", "%7C");
  return CURL(encodedUrl);
}

CVariant CPVRGUIHbbTVApplication::LocaleResult(const std::string& method,
                                               const CLanguage& language,
                                               const CTerritory& country)
{
  if (method == "Configuration.getPreferredAudioLanguage")
    return language.Audio().AsIso6392T();
  if (method == "Configuration.getPreferredAudioLanguage47")
    return language.Audio().ToString();
  if (method == "Configuration.getPreferredSubtitleLanguage")
    return language.Subtitle().AsIso6392T();
  if (method == "Configuration.getPreferredSubtitleLanguage47")
    return language.Subtitle().ToString();
  if (method == "Configuration.getPreferredUILanguage")
    return language.UI().AsIso6392T();
  if (method == "Configuration.getCountryId")
    return country.AsIso3166_1Alpha3();
  return {};
}

std::string CPVRGUIHbbTVApplication::OnViewPageRequest(WebViewId view, const std::string& body)
{
  CVariant request;
  CVariant response(CVariant::VariantTypeObject);

  const bool parsed = CJSONVariantParser::Parse(body, request, MAX_BRIDGE_REQUEST_DEPTH);
  if (parsed && !KODI::UTILITY::RandomTokenMatches(
                    m_secret, std::as_const(request)["token"]["secret"].asString()))
  {
    bool first;
    {
      std::unique_lock lock(m_critSection);
      first = !std::exchange(m_refusedWithoutSecret, true);
    }
    if (first)
      CLog::Log(LOGDEBUG, "HbbTV bridge: refusing requests without the application's secret");
    response["error"] = "SecurityError";
  }
  else if (!parsed || !request.isMember("method"))
  {
    CLog::Log(LOGERROR, "HbbTV bridge: invalid request of {} bytes", body.size());
    response["error"] = "InvalidRequest";
  }
  else
  {
    const std::string method = request["method"].asString();
    CVariant result;
    bool known = true;
    if (IsCurrentChannelRequest(method) && (!HasBroadcast() || ServiceDeselected()))
      response["error"] = "SecurityError";
    else if (HandleMethod(method, request["params"], result, known))
      response["result"] = result;
    if (known)
      CLog::Log(LOGDEBUG, "HbbTV bridge: {}", method);
  }

  std::string output;
  CJSONVariantWriter::Write(response, output, true);
  return output;
}

bool CPVRGUIHbbTVApplication::AcceptsKey(int virtualKey) const
{
  std::unique_lock lock(m_critSection);
  return (m_keySet & KeySetOf(virtualKey)) != 0;
}

bool CPVRGUIHbbTVApplication::IsTextInputActive() const
{
  std::unique_lock lock(m_critSection);
  return m_textInputActive;
}

bool CPVRGUIHbbTVApplication::HasTextFocus() const
{
  return Views().HasViewTextFocus(View());
}

void CPVRGUIHbbTVApplication::SendKey(int virtualKey) const
{
  SendKeyEvent(virtualKey, true);
  SendKeyEvent(virtualKey, false);
}

void CPVRGUIHbbTVApplication::SendKeyEvent(int virtualKey, bool down) const
{
  RunScript(KeyEventScript(virtualKey, down ? "keydown" : "keyup"));
}

bool CPVRGUIHbbTVApplication::SendKeyInPlaceOf(const WebKey& key, bool down, bool keptPress) const
{
  return Views().SendKeyInPlaceOf(View(), key, down, keptPress);
}

WebKeyTarget CPVRGUIHbbTVApplication::OnViewKey(WebViewId view,
                                                const WebKey& key,
                                                bool down,
                                                bool repeat)
{
  return m_keyRouter.OnKey(key, down, repeat);
}

void CPVRGUIHbbTVApplication::OnViewKeyHeld(WebViewId view)
{
  m_keyRouter.OnKeyHeld();
}

bool CPVRGUIHbbTVApplication::TakesPointer() const
{
  {
    std::unique_lock lock(m_critSection);
    if (!m_shown)
      return false;
  }
  return !m_keyPolicy.KodiTakesKeys();
}

std::optional<CRect> CPVRGUIHbbTVApplication::OnViewPointerArea(WebViewId view)
{
  if (!TakesPointer())
    return {};

  const RESOLUTION_INFO resolution = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  std::unique_lock lock(m_critSection);
  return ScreenPixelsToGui(m_pageRect, resolution);
}

// Kodi's view settings, the display or the broadcast's aspect ratio may have changed since the
// broadcast was placed.
CRect CPVRGUIHbbTVApplication::OnViewPageRect(WebViewId view)
{
  const BroadcastPicture broadcast = m_broadcastView();
  const CRect page = PageRect(broadcast.videoSettings);
  bool moved;
  {
    std::unique_lock lock(m_critSection);
    m_pageRect = page;
    moved = m_shown && (page != m_presentedPage || broadcast.aspect != m_presentedAspect);
  }
  if (moved)
    ApplyBroadcastPresentation();
  return page;
}

bool CPVRGUIHbbTVApplication::OnViewTakesKeys(WebViewId view)
{
  return !m_keyPolicy.KodiTakesKeys();
}

bool CPVRGUIHbbTVApplication::OnAction(const CAction& action)
{
  // Kodi keeps drawing its pointer over the page that takes it, and does nothing else with it.
  if (action.IsMouse() || action.IsGesture())
    return TakesPointer();

  const std::optional<WebRemoteKey> key = WebRemoteKeyFor(action);
  if (!key)
    return false;

  switch (m_keyRouter.OnRemoteKey(WebKeyFor(*key)))
  {
    case WebKeyTarget::PAGE:
      Views().SendKey(View(), *key, true);
      Views().SendKey(View(), *key, false);
      return true;
    case WebKeyTarget::KODI:
      return false;
    default:
      return true;
  }
}

void CPVRGUIHbbTVApplication::ShowKeyboard()
{
  if (!IsTextInputActive())
    return;

  std::string text;
  const bool ok = CGUIKeyboardFactory::ShowAndGetInput(
      text, CVariant{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(29998)},
      true);
  {
    std::unique_lock lock(m_critSection);
    m_textInputActive = false;
  }
  if (ok)
    RunScript(TextInputScript(text));
}

void CPVRGUIHbbTVApplication::ResetBroadcastPresentation()
{
  ResetPresentation(true);
}

// A view that is gone holds no layer any more; one that stays presents the broadcast once the
// media of its document left the layer.
void CPVRGUIHbbTVApplication::ResetPresentation(bool viewGone)
{
  {
    std::unique_lock lock(m_critSection);
    if (m_videoRect.IsEmpty() && !m_presentationSuspended &&
        !(viewGone && (m_videoLayerHeld || m_serviceDeselected || m_shown)))
      return;
    m_videoRect = CRect();
    m_presentationSuspended = false;
    if (viewGone)
    {
      m_videoLayerHeld = false;
      m_serviceDeselected = false;
      m_shown = false;
    }
  }
  if (!viewGone)
    OfferVideoLayer(false);
  ApplyBroadcastPresentation();
}

void CPVRGUIHbbTVApplication::OnViewCreated(WebViewId view)
{
  {
    std::unique_lock lock(m_critSection);
    m_view = view;
  }
  Views().LoadUrl(view, m_url);
}

void CPVRGUIHbbTVApplication::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  ResetBroadcastPresentation();
}

void CPVRGUIHbbTVApplication::OnViewClosed(WebViewId view)
{
  {
    std::unique_lock lock(m_critSection);
    m_refusedDocumentUrls.erase(view);
  }
  ResetBroadcastPresentation();
}

void CPVRGUIHbbTVApplication::OnViewNewDocument(WebViewId view, const std::string& url)
{
  // A new document starts with a fresh key set and the broadcast in full screen until it asks
  // otherwise.
  bool first = false;
  {
    std::unique_lock lock(m_critSection);
    m_handover = false;
    m_keySet = 0;
    if (url.size() > MAX_URL_BYTES)
    {
      m_documentOrigin.clear();
      first = m_refusedDocumentUrls.insert(view).second;
    }
    else
      m_documentOrigin = OriginOf(url);
  }
  if (first)
    CLog::Log(LOGDEBUG, "HbbTV bridge: refusing new document URL of view {}, size {}", view,
              url.size());
  ResetPresentation(false);
}

std::optional<WebDocument> CPVRGUIHbbTVApplication::OnViewDocumentRequest(
    WebViewId view, const WebDocumentRequest& document)
{
  std::string userAgent;
  {
    std::unique_lock lock(m_critSection);
    userAgent = m_userAgent;
  }
  return FetchDocument(document.url, userAgent, document.cookies);
}

bool CPVRGUIHbbTVApplication::ResourceUrlWithinBounds(const std::string& url) const
{
  return url.size() <= MAX_URL_BYTES ||
         (url.size() <= MAX_URL_BYTES + ORB_PLAYER_BASE_PREFIX.size() &&
          StringUtils::StartsWith(url, ORB_PLAYER_BASE_PREFIX));
}

std::optional<WebResource> CPVRGUIHbbTVApplication::OnViewResourceRequest(WebViewId view,
                                                                          const std::string& url)
{
  std::string documentOrigin;
  {
    std::unique_lock lock(m_critSection);
    documentOrigin = m_documentOrigin;
  }
  WebResource resource;
  resource.body = PlayerPage(url, m_secret, documentOrigin);
  if (resource.body.empty())
    return {};

  resource.mimeType = "text/html";
  resource.charset = "UTF-8";
  resource.noStore = true;
  return resource;
}
