/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebChannel.h"

#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "web/IWebBackend.h"
#include "web/filters/ContentRuleMatcher.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

using namespace KODI::WEB;

namespace
{
constexpr const char* KIND_REQUEST = "req";
constexpr const char* KIND_REPLY = "rep";
constexpr const char* KIND_EVENT = "ev";
inline constexpr std::size_t MAX_CHANNEL_ENVELOPE_DEPTH = 2;

unsigned int AddBody(std::vector<std::string_view>& bodies, std::string_view body)
{
  bodies.emplace_back(body);
  return static_cast<unsigned int>(bodies.size() - 1);
}

CVariant ViewBody(WebViewId view)
{
  CVariant body(CVariant::VariantTypeObject);
  body["view"] = view;
  return body;
}

CVariant SetupToVariant(const WebViewSetup& setup, std::vector<std::string_view>& bodies)
{
  CVariant headers(CVariant::VariantTypeArray);
  for (const auto& [name, value] : setup.loadHeaders)
  {
    CVariant header(CVariant::VariantTypeObject);
    header["name"] = name;
    header["value"] = value;
    headers.push_back(std::move(header));
  }

  CVariant scripts(CVariant::VariantTypeArray);
  for (const WebScript& script : setup.documentStartScripts)
  {
    CVariant entry(CVariant::VariantTypeObject);
    entry["source"] = AddBody(bodies, script.source);
    entry["allFrames"] = script.allFrames;
    scripts.push_back(std::move(entry));
  }

  CVariant filters(CVariant::VariantTypeArray);
  for (const WebContentFilter& filter : setup.contentFilters)
  {
    CVariant entry(CVariant::VariantTypeObject);
    entry["name"] = filter.name;
    entry["rules"] = AddBody(bodies, filter.rules);
    filters.push_back(std::move(entry));
  }

  CVariant result(CVariant::VariantTypeObject);
  result["storageProfile"] = setup.storageProfile;
  result["userAgent"] = setup.userAgent;
  result["loadHeaders"] = std::move(headers);
  result["viewportWidth"] = setup.viewportWidth;
  result["viewportHeight"] = setup.viewportHeight;
  result["documentStartScripts"] = std::move(scripts);
  result["contentFilters"] = std::move(filters);
  result["contentFilterLists"] = setup.contentFilterLists;
  result["transparent"] = setup.transparent;
  result["pageRequestPrompt"] = setup.pageRequestPrompt;
  result["ownedSchemes"] = setup.ownedSchemes;
  result["documentRequests"] = setup.documentRequests;
  result["softwareVideoDecoding"] = setup.softwareVideoDecoding;
  result["encryptedMedia"] = setup.encryptedMedia;
  result["uplink"] = setup.uplink;
  return result;
}

const char* TargetName(WebKeyTarget target)
{
  switch (target)
  {
    case WebKeyTarget::PAGE:
      return "page";
    case WebKeyTarget::KODI:
      return "kodi";
    case WebKeyTarget::HOLD:
      return "hold";
    case WebKeyTarget::NONE:
      break;
  }
  return "none";
}

const char* NavigationName(WebNavigation navigation)
{
  switch (navigation)
  {
    case WebNavigation::BACK:
      return "navigation.back";
    case WebNavigation::FORWARD:
      return "navigation.forward";
    case WebNavigation::RELOAD:
      break;
  }
  return "navigation.reload";
}

/*!
 * Reads the members of an object of a message. A member that is missing or out of range fails the
 * reader, which then returns empty values.
 */
class CReader
{
public:
  CReader(const CVariant& object, const WebChannelMessage& message)
    : m_object(object),
      m_message(message)
  {
  }

  bool Failed() const { return !m_error.empty(); }
  const std::string& Error() const { return m_error; }

  const CVariant* Object(const std::string& key) { return Member(key, &CVariant::isObject); }

  std::string String(const std::string& key)
  {
    const CVariant* value = Member(key, &CVariant::isString);
    return value ? value->asString() : std::string{};
  }

  // A member that may be absent; empty where it is, failed where it is not a string
  std::string OptionalString(const std::string& key)
  {
    const CVariant* value = m_object.find(key);
    if (value && !value->isString())
    {
      Fail(key);
      return std::string{};
    }
    return value ? value->asString() : std::string{};
  }

  bool Bool(const std::string& key)
  {
    const CVariant* value = Member(key, &CVariant::isBoolean);
    return value && value->asBoolean();
  }

  uint64_t Unsigned(const std::string& key, uint64_t max = std::numeric_limits<uint64_t>::max())
  {
    const CVariant* value = Member(key, &CVariant::isInteger);
    if (!value)
      return 0;
    if ((value->isSignedInteger() && value->asInteger() < 0) || value->asUnsignedInteger() > max)
    {
      Fail(key);
      return 0;
    }
    return value->asUnsignedInteger();
  }

  int Integer(const std::string& key)
  {
    const CVariant* value = Member(key, &CVariant::isInteger);
    if (!value)
      return 0;
    if (value->isUnsignedInteger() ? !std::in_range<int>(value->asUnsignedInteger())
                                   : !std::in_range<int>(value->asInteger()))
    {
      Fail(key);
      return 0;
    }
    return static_cast<int>(value->asInteger());
  }

  WebViewId View()
  {
    const auto view =
        static_cast<WebViewId>(Unsigned("view", std::numeric_limits<WebViewId>::max()));
    if (view == INVALID_WEB_VIEW)
      Fail("view");
    return view;
  }

  std::string Body(const std::string& key)
  {
    const uint64_t index = Unsigned(key);
    if (Failed())
      return {};
    if (index >= m_message.bodies.size())
    {
      Fail(key);
      return {};
    }
    return std::string(m_message.bodies[index]);
  }

private:
  const CVariant* Member(const std::string& key, bool (CVariant::*isType)() const)
  {
    const CVariant* value = m_object.find(key);
    if (!value || !(value->*isType)())
    {
      Fail(key);
      return nullptr;
    }
    return value;
  }

  void Fail(const std::string& key)
  {
    if (m_error.empty())
      m_error = "member \"" + key + "\" missing or invalid";
  }

  const CVariant& m_object;
  const WebChannelMessage& m_message;
  std::string m_error;
};

using Handler = std::optional<CVariant> (*)(CReader& reader,
                                            WebRequestId request,
                                            IWebBackendObserver& observer);

std::optional<CVariant> ReceiveViewCreated(CReader& reader,
                                           WebRequestId,
                                           IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  if (!reader.Failed())
    observer.OnViewCreated(view);
  return {};
}

std::optional<CVariant> ReceiveViewVideo(CReader& reader,
                                         WebRequestId,
                                         IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string videoId = reader.String("videoId");
  if (!reader.Failed())
    observer.OnViewVideo(view, videoId);
  return {};
}

std::optional<CVariant> ReceiveViewUnavailable(CReader& reader,
                                               WebRequestId,
                                               IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string reason = reader.String("reason");
  if (!reader.Failed())
    observer.OnViewUnavailable(view, reason);
  return {};
}

std::optional<CVariant> ReceiveViewClosed(CReader& reader,
                                          WebRequestId,
                                          IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  if (!reader.Failed())
    observer.OnViewClosed(view);
  return {};
}

std::optional<CVariant> ReceiveViewExit(CReader& reader,
                                        WebRequestId,
                                        IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  if (!reader.Failed())
    observer.OnViewExit(view);
  return {};
}

std::optional<CVariant> ReceiveNewDocument(CReader& reader,
                                           WebRequestId,
                                           IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string url = reader.String("url");
  if (!reader.Failed())
    observer.OnViewNewDocument(view, url);
  return {};
}

std::optional<CVariant> ReceiveUrl(CReader& reader, WebRequestId, IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string url = reader.String("url");
  if (!reader.Failed())
    observer.OnViewUrl(view, url);
  return {};
}

std::optional<CVariant> ReceiveTitle(CReader& reader, WebRequestId, IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string title = reader.String("title");
  if (!reader.Failed())
    observer.OnViewTitle(view, title);
  return {};
}

std::optional<CVariant> ReceiveHistory(CReader& reader, WebRequestId, IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const bool canGoBack = reader.Bool("canGoBack");
  const bool canGoForward = reader.Bool("canGoForward");
  if (!reader.Failed())
    observer.OnViewHistory(view, canGoBack, canGoForward);
  return {};
}

std::optional<CVariant> ReceivePageRequest(CReader& reader,
                                           WebRequestId request,
                                           IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string body = reader.Body("body");
  if (!reader.Failed())
    observer.OnViewPageRequest(view, request, body);
  return {};
}

std::optional<CVariant> ReceiveDocumentRequest(CReader& reader,
                                               WebRequestId request,
                                               IWebBackendObserver& observer)
{
  WebDocumentRequest document;
  const WebViewId view = reader.View();
  document.url = reader.String("url");
  document.mimeType = reader.String("mimeType");
  document.cookies = reader.String("cookies");
  if (!reader.Failed())
    observer.OnViewDocumentRequest(view, request, document);
  return {};
}

std::optional<CVariant> ReceiveResourceRequest(CReader& reader,
                                               WebRequestId request,
                                               IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  const std::string url = reader.String("url");
  if (!reader.Failed())
    observer.OnViewResourceRequest(view, request, url);
  return {};
}

std::optional<CVariant> ReceiveKey(CReader& reader, WebRequestId, IWebBackendObserver& observer)
{
  WebKey key;
  const WebViewId view = reader.View();
  key.code = reader.Integer("code");
  key.keysym.scancode =
      static_cast<uint32_t>(reader.Unsigned("scancode", std::numeric_limits<uint32_t>::max()));
  key.keysym.sym = static_cast<XBMCKey>(reader.Unsigned("sym", XBMCK_LAST - 1));
  key.keysym.mod =
      static_cast<XBMCMod>(reader.Unsigned("mod", std::numeric_limits<uint16_t>::max()));
  key.keysym.unicode =
      static_cast<uint16_t>(reader.Unsigned("unicode", std::numeric_limits<uint16_t>::max()));
  key.combination = reader.Bool("combination");
  key.text = reader.Bool("text");
  const bool down = reader.Bool("down");
  const bool repeat = reader.Bool("repeat");
  if (reader.Failed())
    return {};

  CVariant reply = ViewBody(view);
  reply["target"] = TargetName(observer.OnViewKey(view, key, down, repeat));
  return reply;
}

std::optional<CVariant> ReceiveKeyHeld(CReader& reader, WebRequestId, IWebBackendObserver& observer)
{
  const WebViewId view = reader.View();
  if (!reader.Failed())
    observer.OnViewKeyHeld(view);
  return {};
}

std::optional<CVariant> ReceiveMediaState(CReader& reader,
                                          WebRequestId,
                                          IWebBackendObserver& observer)
{
  WebMediaState state;
  const WebViewId view = reader.View();
  state.video = reader.Bool("video");
  state.audio = reader.Bool("audio");
  state.playing = !reader.Bool("paused");
  if (!reader.Failed())
    observer.OnViewMediaState(view, state);
  return {};
}

std::optional<CVariant> ReceiveStorageCleared(CReader& reader,
                                              WebRequestId,
                                              IWebBackendObserver& observer)
{
  const std::string profile = reader.String("profile");
  if (!reader.Failed())
    observer.OnStorageCleared(profile);
  return {};
}

std::optional<CVariant> ReceiveFilterListPrepared(CReader& reader,
                                                  WebRequestId,
                                                  IWebBackendObserver& observer)
{
  const std::string name = reader.String("name");
  const bool prepared = reader.Bool("prepared");
  if (!reader.Failed())
    observer.OnContentFilterListPrepared(name, prepared);
  return {};
}

std::optional<CVariant> ReceiveFilterListProgress(CReader& reader,
                                                  WebRequestId,
                                                  IWebBackendObserver& observer)
{
  const std::string name = reader.String("name");
  const std::string stage = reader.String("stage");
  const uint64_t done = reader.Unsigned("done");
  const uint64_t total = reader.Unsigned("total");
  if (!reader.Failed() && stage == "compile")
    observer.OnContentFilterListCompiling(name, done, total);
  return {};
}

std::optional<CVariant> ReceiveContentCheck(CReader& reader,
                                            WebRequestId,
                                            IWebBackendObserver& observer)
{
  ContentLoad load;
  const WebViewId view = reader.View();
  load.url = reader.String("url");
  load.topUrl = reader.String("topUrl");
  const bool mainFrame = reader.Bool("mainFrame");
  const std::string method = reader.String("method");
  const std::string accept = reader.String("accept");
  const bool range = reader.Bool("range");
  const bool ping = reader.Bool("ping");
  if (reader.Failed())
    return {};

  load.types = GuessContentResourceTypes(mainFrame, method, accept, load.url, range, ping);
  std::string style;
  const bool block = observer.OnViewContentCheck(view, load, style);

  CVariant reply = ViewBody(view);
  reply["block"] = block;
  reply["style"] = style;
  return reply;
}

std::optional<CVariant> ReceiveEngineAbilities(CReader& reader,
                                               WebRequestId,
                                               IWebBackendObserver& observer)
{
  WebEngineAbilities abilities;
  abilities.engine = reader.String("engine");
  abilities.product = reader.OptionalString("product");
  abilities.encryptedMedia = reader.Bool("encryptedMedia");
  abilities.cdmFromKodi = reader.Bool("cdmFromKodi");
  abilities.uplink = reader.Bool("uplink");
  abilities.videoToKodi = reader.Bool("videoToKodi");
  abilities.audioToKodi = reader.Bool("audioToKodi");
  abilities.contentRules = reader.Bool("contentRules");
  if (!reader.Failed())
    observer.OnEngineAbilities(abilities);
  return {};
}

std::optional<CVariant> ReceiveEngineReady(CReader& reader,
                                           WebRequestId,
                                           IWebBackendObserver& observer)
{
  if (!reader.Failed())
    observer.OnEngineReady();
  return {};
}

struct Operation
{
  std::string_view kind;
  std::string_view name;
  Handler handler;
};

constexpr std::array<Operation, 21> OPERATIONS{{
    {KIND_EVENT, "engine.abilities", ReceiveEngineAbilities},
    {KIND_EVENT, "engine.ready", ReceiveEngineReady},
    {KIND_EVENT, "view.created", ReceiveViewCreated},
    {KIND_EVENT, "view.video", ReceiveViewVideo},
    {KIND_EVENT, "view.unavailable", ReceiveViewUnavailable},
    {KIND_EVENT, "view.closed", ReceiveViewClosed},
    {KIND_EVENT, "view.exit", ReceiveViewExit},
    {KIND_EVENT, "navigation.document", ReceiveNewDocument},
    {KIND_EVENT, "navigation.url", ReceiveUrl},
    {KIND_EVENT, "navigation.title", ReceiveTitle},
    {KIND_EVENT, "navigation.state", ReceiveHistory},
    {KIND_REQUEST, "channel.page", ReceivePageRequest},
    {KIND_REQUEST, "channel.document", ReceiveDocumentRequest},
    {KIND_REQUEST, "channel.resource", ReceiveResourceRequest},
    {KIND_REQUEST, "input.key", ReceiveKey},
    {KIND_EVENT, "input.held", ReceiveKeyHeld},
    {KIND_EVENT, "media.state", ReceiveMediaState},
    {KIND_EVENT, "profile.cleared", ReceiveStorageCleared},
    {KIND_EVENT, "filter.prepared", ReceiveFilterListPrepared},
    {KIND_EVENT, "filter.progress", ReceiveFilterListProgress},
    {KIND_REQUEST, "filter.check", ReceiveContentCheck},
}};

} // namespace

void CWebChannel::OpenView(WebViewId view, const WebViewSetup& setup)
{
  std::vector<std::string_view> bodies;
  CVariant body = ViewBody(view);
  body["setup"] = SetupToVariant(setup, bodies);
  Send(KIND_EVENT, 0, "view.open", body, std::move(bodies));
}

void CWebChannel::CloseView(WebViewId view)
{
  Send(KIND_EVENT, 0, "view.close", ViewBody(view), {});
}

void CWebChannel::ClearStorage(const std::string& profile)
{
  CVariant body(CVariant::VariantTypeObject);
  body["profile"] = profile;
  Send(KIND_EVENT, 0, "profile.clear", body, {});
}

void CWebChannel::SetContentFilterList(const std::string& name,
                                       const std::optional<std::string_view>& rules)
{
  CVariant body(CVariant::VariantTypeObject);
  body["name"] = name;
  if (!rules)
  {
    Send(KIND_EVENT, 0, "filter.remove", body, {});
    return;
  }

  std::vector<std::string_view> bodies;
  body["rules"] = AddBody(bodies, *rules);
  Send(KIND_EVENT, 0, "filter.list", body, std::move(bodies));
}

void CWebChannel::SetViewVisible(WebViewId view, bool visible)
{
  Send(KIND_EVENT, 0, visible ? "view.show" : "view.hide", ViewBody(view), {});
}

void CWebChannel::LoadUrl(WebViewId view, const std::string& url)
{
  CVariant body = ViewBody(view);
  body["url"] = url;
  Send(KIND_EVENT, 0, "navigation.load", body, {});
}

void CWebChannel::Navigate(WebViewId view, WebNavigation navigation)
{
  Send(KIND_EVENT, 0, NavigationName(navigation), ViewBody(view), {});
}

void CWebChannel::RunScript(WebViewId view, const std::string& script)
{
  std::vector<std::string_view> bodies;
  CVariant body = ViewBody(view);
  body["script"] = AddBody(bodies, script);
  Send(KIND_EVENT, 0, "channel.script", body, std::move(bodies));
}

void CWebChannel::AnswerPageRequest(WebViewId view, WebRequestId request, const std::string& answer)
{
  std::vector<std::string_view> bodies;
  CVariant body = ViewBody(view);
  body["answer"] = AddBody(bodies, answer);
  Send(KIND_REPLY, request, "channel.page", body, std::move(bodies));
}

void CWebChannel::AnswerDocumentRequest(WebViewId view,
                                        WebRequestId request,
                                        const std::optional<WebDocument>& document)
{
  if (!document)
  {
    SendAnswer(view, request, "channel.document", "document", nullptr, {});
    return;
  }

  std::vector<std::string_view> bodies;
  CVariant answer(CVariant::VariantTypeObject);
  answer["url"] = document->url;
  answer["mimeType"] = document->mimeType;
  answer["charset"] = document->charset;
  answer["body"] = AddBody(bodies, document->body);
  answer["setCookies"] = document->setCookies;
  SendAnswer(view, request, "channel.document", "document", &answer, std::move(bodies));
}

void CWebChannel::AnswerResourceRequest(WebViewId view,
                                        WebRequestId request,
                                        const std::optional<WebResource>& resource)
{
  if (!resource)
  {
    SendAnswer(view, request, "channel.resource", "resource", nullptr, {});
    return;
  }

  std::vector<std::string_view> bodies;
  CVariant answer(CVariant::VariantTypeObject);
  answer["mimeType"] = resource->mimeType;
  answer["charset"] = resource->charset;
  answer["body"] = AddBody(bodies, resource->body);
  answer["noStore"] = resource->noStore;
  SendAnswer(view, request, "channel.resource", "resource", &answer, std::move(bodies));
}

bool CWebChannel::Receive(const WebChannelMessage& message, IWebBackendObserver& observer)
{
  CVariant envelope;
  if (!CJSONVariantParser::Parse(message.envelope, envelope, MAX_CHANNEL_ENVELOPE_DEPTH) ||
      !envelope.isObject())
  {
    CLog::Log(LOGERROR, "CWebChannel: the engine sent a message that is no JSON object");
    return false;
  }

  CReader reader(envelope, message);
  const uint64_t version = reader.Unsigned("v");
  if (!reader.Failed() && version != VERSION)
  {
    CLog::Log(LOGERROR, "CWebChannel: the engine speaks version {} of the channel, Kodi {}",
              version, VERSION);
    return false;
  }

  const std::string kind = reader.String("k");
  const uint64_t id = reader.Unsigned("id");
  const std::string operation = reader.String("op");
  const CVariant* body = reader.Object("b");
  if (reader.Failed())
  {
    CLog::Log(LOGERROR, "CWebChannel: the engine sent an invalid envelope, {}", reader.Error());
    return false;
  }

  const auto it = std::ranges::find_if(OPERATIONS, [&kind, &operation](const Operation& entry)
                                       { return entry.kind == kind && entry.name == operation; });
  if (it == OPERATIONS.end() && kind == KIND_EVENT)
  {
    CLog::Log(LOGDEBUG, "CWebChannel: ignoring event {} of the engine", operation);
    return true;
  }
  if (it == OPERATIONS.end())
  {
    CLog::Log(LOGERROR, "CWebChannel: the engine sent {} {}, which is no operation of the channel",
              kind, operation);
    return false;
  }

  CReader arguments(*body, message);
  const std::optional<CVariant> reply = it->handler(arguments, id, observer);
  if (arguments.Failed())
  {
    CLog::Log(LOGERROR, "CWebChannel: the engine sent {} {} with {}", kind, operation,
              arguments.Error());
    return false;
  }

  if (reply)
    Send(KIND_REPLY, id, operation.c_str(), *reply, {});
  return true;
}

bool CWebChannel::Send(const char* kind,
                       uint64_t id,
                       const char* operation,
                       const CVariant& body,
                       std::vector<std::string_view> bodies)
{
  CVariant envelope(CVariant::VariantTypeObject);
  envelope["v"] = VERSION;
  envelope["k"] = kind;
  envelope["id"] = id;
  envelope["op"] = operation;
  envelope["b"] = body;

  WebChannelMessage message;
  if (!CJSONVariantWriter::Write(envelope, message.envelope, true))
  {
    CLog::Log(LOGERROR, "CWebChannel: cannot write {} {}, it holds a string that is not UTF-8",
              kind, operation);
    return false;
  }
  message.bodies = std::move(bodies);
  m_transport.Send(message);
  return true;
}

void CWebChannel::SendAnswer(WebViewId view,
                             WebRequestId request,
                             const char* operation,
                             const char* member,
                             const CVariant* answer,
                             std::vector<std::string_view> bodies)
{
  CVariant body = ViewBody(view);
  if (answer)
  {
    CVariant full = body;
    full[member] = *answer;
    if (Send(KIND_REPLY, request, operation, full, std::move(bodies)))
      return;
  }
  // The engine waits for every answer, so one that cannot be written goes without its content
  Send(KIND_REPLY, request, operation, body, {});
}
