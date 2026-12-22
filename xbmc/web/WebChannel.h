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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class CVariant;

namespace KODI::WEB
{
class IWebBackendObserver;

/*!
 * One message of a CWebChannel: a JSON envelope and the bodies it refers to. The bodies are valid
 * for as long as the message is.
 */
struct WebChannelMessage
{
  std::string envelope;
  std::vector<std::string_view> bodies;
};

/*!
 * Carries the messages of a CWebChannel to the engine, such as a connection to its process.
 */
class IWebChannelTransport
{
public:
  virtual ~IWebChannelTransport() = default;

  //! Called from any thread, also from inside CWebChannel::Receive().
  virtual void Send(const WebChannelMessage& message) = 0;
};

/*!
 * \brief The operations of IWebBackend as messages, for an engine in another process.
 *
 * Every message is an envelope {"v":1,"k":kind,"id":n,"op":"<group>.<operation>","b":{...}} with
 * the bodies that travel next to it. A body is opaque bytes: "b" names it by its index into
 * WebChannelMessage::bodies. Kind "req" is answered by one "rep" of the same "op" and "id", "ev"
 * by none; "id" of an "ev" is 0. The members of "b" are those of WebTypes.h, by the same names.
 *
 * Kodi to the engine:
 * - ev view.open: view, setup (WebViewSetup; placement "page" or "overlay", loadHeaders as
 *   [{name, value}], documentStartScripts as [{source: body, allFrames}], contentFilters as
 *   [{name, rules: body}], encryptedMedia)
 * - ev view.close, view.show, view.hide: view
 * - ev navigation.load: view, url
 * - ev navigation.back, navigation.forward, navigation.reload: view
 * - ev channel.script: view, script (body)
 * - rep channel.page: view, answer (body)
 * - rep channel.document: view, and unless the engine loads it itself document (WebDocument, its
 *   body a body)
 * - rep channel.resource: view, and unless there is none resource (WebResource, its body a body)
 * - rep input.key: view, target ("page", "kodi", "none" or "hold")
 * - ev profile.clear: profile
 * - ev filter.list: name, rules (body); ev filter.remove: name
 * - rep filter.check: view, block, style (a style sheet hiding elements of the document,
 *   empty for none)
 *
 * The engine to Kodi, "id" of a "req" being its WebRequestId:
 * - ev engine.abilities: engine, encryptedMedia, cdmFromKodi, videoToKodi, contentRules
 *   (WebEngineAbilities)
 * - ev engine.ready
 * - ev view.created, view.closed, input.held: view
 * - ev view.video: view, videoId (string)
 * - ev view.unavailable: view, reason
 * - ev navigation.document, navigation.url: view, url
 * - ev navigation.title: view, title
 * - ev navigation.state: view, canGoBack, canGoForward
 * - req channel.page: view, body (body)
 * - req channel.document: view, url, mimeType, cookies
 * - req channel.resource: view, url
 * - req input.key: view, code, scancode, sym, mod, unicode, combination, down, repeat
 * - ev media.state: view, video, audio, paused (WebMediaState, "paused" for none playing)
 * - ev profile.cleared: profile
 * - ev filter.prepared: name, prepared
 * - ev filter.progress: name, stage ("compile"; another stage is ignored), done, total
 * - req filter.check: view, url, topUrl, mainFrame, method, accept, range, ping; from an
 *   engine that applies no content rules, once per load
 *
 * An event of the engine that is none of these is ignored, so that an engine may report more than
 * this version of Kodi takes. Any other message of another version, or one that breaks these
 * rules, ends the connection.
 */
class CWebChannel
{
public:
  static constexpr unsigned int VERSION = 1;

  explicit CWebChannel(IWebChannelTransport& transport) : m_transport(transport) {}

  void OpenView(WebViewId view, const WebViewSetup& setup);
  void CloseView(WebViewId view);
  void ClearStorage(const std::string& profile);
  //! std::nullopt drops the list.
  void SetContentFilterList(const std::string& name, const std::optional<std::string_view>& rules);
  void SetViewVisible(WebViewId view, bool visible);
  void LoadUrl(WebViewId view, const std::string& url);
  void Navigate(WebViewId view, WebNavigation navigation);
  void RunScript(WebViewId view, const std::string& script);
  void AnswerPageRequest(WebViewId view, WebRequestId request, const std::string& answer);
  void AnswerDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebDocument>& document);
  void AnswerResourceRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebResource>& resource);

  /*!
   * \brief Make the observer call a message of the engine stands for.
   * \return false if the connection has to end, for the reason logged.
   */
  bool Receive(const WebChannelMessage& message, IWebBackendObserver& observer);

private:
  bool Send(const char* kind,
            uint64_t id,
            const char* operation,
            const CVariant& body,
            std::vector<std::string_view> bodies);
  void SendAnswer(WebViewId view,
                  WebRequestId request,
                  const char* operation,
                  const char* member,
                  const CVariant* answer,
                  std::vector<std::string_view> bodies);

  IWebChannelTransport& m_transport;
};

} // namespace KODI::WEB
