/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/JSONVariantParser.h"
#include "utils/Variant.h"
#include "web/IWebBackend.h"
#include "web/WebChannel.h"
#include "web/filters/ContentRuleMatcher.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
struct Sent
{
  std::string envelope;
  std::vector<std::string> bodies;
};

class CRecordingTransport : public IWebChannelTransport
{
public:
  void Send(const WebChannelMessage& message) override
  {
    m_sent.push_back({message.envelope, {message.bodies.begin(), message.bodies.end()}});
  }

  std::vector<Sent> m_sent;
};

class CRecordingObserver : public IWebBackendObserver
{
public:
  void OnEngineStale() override { m_calls.emplace_back("stale"); }
  void OnEngineAbilities(const WebEngineAbilities& abilities) override
  {
    m_calls.push_back(fmt::format("abilities {} {} {} {} {} {} {} {}", abilities.engine,
                                  abilities.product, abilities.encryptedMedia,
                                  abilities.cdmFromKodi, abilities.uplink, abilities.videoToKodi,
                                  abilities.audioToKodi, abilities.contentRules));
  }
  void OnEngineReady() override { m_calls.emplace_back("ready"); }
  void OnViewVideo(WebViewId view, const std::string& videoId) override
  {
    m_calls.push_back(fmt::format("video {} {}", view, videoId));
  }
  void OnViewCreated(WebViewId view) override
  {
    m_calls.push_back(fmt::format("created {}", view));
  }
  void OnViewUnavailable(WebViewId view, const std::string& reason) override
  {
    m_calls.push_back(fmt::format("unavailable {} {}", view, reason));
  }
  void OnViewClosed(WebViewId view) override { m_calls.push_back(fmt::format("closed {}", view)); }
  void OnViewExit(WebViewId view) override { m_calls.push_back(fmt::format("exit {}", view)); }
  void OnViewNewDocument(WebViewId view, const std::string& url) override
  {
    m_calls.push_back(fmt::format("new document {} {}", view, url));
  }
  void OnViewUrl(WebViewId view, const std::string& url) override
  {
    m_calls.push_back(fmt::format("url {} {}", view, url));
  }
  void OnViewTitle(WebViewId view, const std::string& title) override
  {
    m_calls.push_back(fmt::format("title {} {}", view, title));
  }
  void OnViewHistory(WebViewId view, bool canGoBack, bool canGoForward) override
  {
    m_calls.push_back(fmt::format("history {} {} {}", view, canGoBack, canGoForward));
  }
  void OnViewPageRequest(WebViewId view, WebRequestId request, const std::string& body) override
  {
    m_calls.push_back(fmt::format("page {} {} {}", view, request, body));
    if (m_channel)
      m_channel->AnswerPageRequest(view, request, m_pageAnswer);
  }
  void OnViewDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const WebDocumentRequest& document) override
  {
    m_calls.push_back(fmt::format("document {} {} {} {} {}", view, request, document.url,
                                  document.mimeType, document.cookies));
  }
  void OnViewResourceRequest(WebViewId view, WebRequestId request, const std::string& url) override
  {
    m_calls.push_back(fmt::format("resource {} {} {}", view, request, url));
  }
  WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat) override
  {
    m_calls.push_back(fmt::format("key {} {} {} {} {} {} {} {} {} {}", view, key.code,
                                  key.keysym.scancode, static_cast<int>(key.keysym.sym),
                                  static_cast<int>(key.keysym.mod), key.keysym.unicode,
                                  key.combination, key.text, down, repeat));
    return WebKeyTarget::HOLD;
  }
  void OnViewKeyHeld(WebViewId view) override { m_calls.push_back(fmt::format("held {}", view)); }
  void OnViewInput(WebViewId view) override {}
  void OnViewMediaState(WebViewId view, const WebMediaState& state) override
  {
    m_calls.push_back(
        fmt::format("media {} {} {} {}", view, state.video, state.audio, state.playing));
  }
  void OnStorageCleared(const std::string& profile) override
  {
    m_calls.push_back(fmt::format("cleared {}", profile));
  }
  void OnContentFilterListPrepared(const std::string& name, bool prepared) override
  {
    m_calls.push_back(fmt::format("filter list {} {}", name, prepared));
  }
  void OnContentFilterListCompiling(const std::string& name, uint64_t done, uint64_t total) override
  {
    m_calls.push_back(fmt::format("compiling {} {}/{}", name, done, total));
  }
  bool OnViewContentCheck(WebViewId view,
                          const ContentLoad& load,
                          std::string& hiddenStyle) override
  {
    m_calls.push_back(fmt::format("check {} {} {} {}", view, load.url, load.topUrl, load.types));
    if (load.types == RESOURCE_TOP_DOCUMENT)
    {
      hiddenStyle = ".ad{display:none}";
      return false;
    }
    return true;
  }
  void OnViewVideoLayer(WebViewId view, bool held) override {}
  void OnViewVideoFrame(WebViewId view, CVideoBuffer* frame, const WebVideoFormat& format) override
  {
  }
  void OnViewVideoRect(WebViewId view, const CRect& rect) override {}
  void OnViewVideoClear(WebViewId view) override {}

  CWebChannel* m_channel{nullptr};
  std::string m_pageAnswer;
  std::vector<std::string> m_calls;
};

WebChannelMessage Message(const std::string& envelope, const std::vector<std::string>& bodies)
{
  return {envelope, {bodies.begin(), bodies.end()}};
}

void ExpectSent(const Sent& sent,
                const std::string& envelope,
                const std::vector<std::string>& bodies)
{
  CVariant actual;
  CVariant expected;
  ASSERT_TRUE(CJSONVariantParser::Parse(sent.envelope, actual)) << sent.envelope;
  ASSERT_TRUE(CJSONVariantParser::Parse(envelope, expected)) << envelope;
  EXPECT_TRUE(actual == expected) << "sent " << sent.envelope << "\nexpected " << envelope;
  EXPECT_EQ(sent.bodies, bodies);
}

struct OutgoingCase
{
  std::function<void(CWebChannel&)> call;
  std::string envelope;
  std::vector<std::string> bodies;
};

WebViewSetup HbbTVSetup()
{
  WebViewSetup setup;
  setup.storageProfile = "hbbtv.00000011";
  setup.userAgent = "Mozilla/5.0 HbbTV/1.6.1";
  setup.loadHeaders = {{"Accept-Language", "de"}};
  setup.viewportWidth = 1280;
  setup.viewportHeight = 720;
  setup.documentStartScripts = {{"var a = 1;", false}, {"var b = 2;", true}};
  setup.transparent = true;
  setup.pageRequestPrompt = "__orb_bridge__";
  setup.ownedSchemes = {"orb"};
  setup.documentRequests = true;
  setup.softwareVideoDecoding = true;
  setup.uplink = "192.168.5.0/24";
  setup.encryptedMedia = true;
  return setup;
}

void OpenHbbTVView(CWebChannel& channel)
{
  channel.OpenView(3, HbbTVSetup());
}

void OpenPageView(CWebChannel& channel)
{
  channel.OpenView(4, WebViewSetup());
}

void OpenFilteredView(CWebChannel& channel)
{
  WebViewSetup setup;
  setup.documentStartScripts = {{"var a = 1;", true}};
  setup.contentFilters = {{"ads.txt", R"([{"action":{"type":"block"}}])"}};
  setup.contentFilterLists = {"easylist", "easyprivacy"};
  setup.encryptedMedia = false;
  channel.OpenView(5, setup);
}

void AnswerWithDocument(CWebChannel& channel)
{
  channel.AnswerDocumentRequest(3, 8,
                                WebDocument{"https://example.org/app/",
                                            "application/vnd.hbbtv.xhtml+xml",
                                            "utf-8",
                                            "<html/>",
                                            {"a=b; Path=/", "c=d"}});
}

void AnswerWithUnwritableDocument(CWebChannel& channel)
{
  channel.AnswerDocumentRequest(
      3, 8, WebDocument{"https://example.org/", "text/html", "", "<html/>", {"a=\xff"}});
}

const std::vector<OutgoingCase> OUTGOING = {
    {OpenHbbTVView,
     R"({"v":1,"k":"ev","id":0,"op":"view.open","b":{"view":3,"setup":{
         "storageProfile":"hbbtv.00000011","userAgent":"Mozilla/5.0 HbbTV/1.6.1",
         "loadHeaders":[{"name":"Accept-Language","value":"de"}],
         "viewportWidth":1280,"viewportHeight":720,
         "documentStartScripts":[{"source":0,"allFrames":false},{"source":1,"allFrames":true}],
         "contentFilters":[],"contentFilterLists":[],
         "transparent":true,"pageRequestPrompt":"__orb_bridge__","ownedSchemes":["orb"],
         "documentRequests":true,"softwareVideoDecoding":true,"encryptedMedia":true,
         "uplink":"192.168.5.0/24"}}})",
     {"var a = 1;", "var b = 2;"}},
    {OpenPageView,
     R"({"v":1,"k":"ev","id":0,"op":"view.open","b":{"view":4,"setup":{
         "storageProfile":"","userAgent":"","loadHeaders":[],
         "viewportWidth":0,"viewportHeight":0,"documentStartScripts":[],"contentFilters":[],
         "contentFilterLists":[],"transparent":false,"pageRequestPrompt":"","ownedSchemes":[],
         "documentRequests":false,"softwareVideoDecoding":false,"encryptedMedia":true,
         "uplink":""}}})",
     {}},
    {OpenFilteredView,
     R"({"v":1,"k":"ev","id":0,"op":"view.open","b":{"view":5,"setup":{
         "storageProfile":"","userAgent":"","loadHeaders":[],
         "viewportWidth":0,"viewportHeight":0,
         "documentStartScripts":[{"source":0,"allFrames":true}],
         "contentFilters":[{"name":"ads.txt","rules":1}],
         "contentFilterLists":["easylist","easyprivacy"],"transparent":false,
         "pageRequestPrompt":"","ownedSchemes":[],"documentRequests":false,
         "softwareVideoDecoding":false,"encryptedMedia":false,"uplink":""}}})",
     {"var a = 1;", R"([{"action":{"type":"block"}}])"}},
    {[](CWebChannel& channel) { channel.ClearStorage("webapp.test"); },
     R"({"v":1,"k":"ev","id":0,"op":"profile.clear","b":{"profile":"webapp.test"}})",
     {}},
    {[](CWebChannel& channel) { channel.SetContentFilterList("easylist", R"([{"a":1}])"); },
     R"({"v":1,"k":"ev","id":0,"op":"filter.list","b":{"name":"easylist","rules":0}})",
     {R"([{"a":1}])"}},
    {[](CWebChannel& channel) { channel.SetContentFilterList("easylist", std::nullopt); },
     R"({"v":1,"k":"ev","id":0,"op":"filter.remove","b":{"name":"easylist"}})",
     {}},
    {[](CWebChannel& channel) { channel.CloseView(3); },
     R"({"v":1,"k":"ev","id":0,"op":"view.close","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel) { channel.SetViewVisible(3, true); },
     R"({"v":1,"k":"ev","id":0,"op":"view.show","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel) { channel.SetViewVisible(3, false); },
     R"({"v":1,"k":"ev","id":0,"op":"view.hide","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel) { channel.LoadUrl(3, "https://e.org/app"); },
     R"({"v":1,"k":"ev","id":0,"op":"navigation.load","b":{"view":3,"url":"https://e.org/app"}})",
     {}},
    {[](CWebChannel& channel) { channel.Navigate(3, WebNavigation::BACK); },
     R"({"v":1,"k":"ev","id":0,"op":"navigation.back","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel) { channel.Navigate(3, WebNavigation::FORWARD); },
     R"({"v":1,"k":"ev","id":0,"op":"navigation.forward","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel) { channel.Navigate(3, WebNavigation::RELOAD); },
     R"({"v":1,"k":"ev","id":0,"op":"navigation.reload","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel) { channel.RunScript(3, "app.show();"); },
     R"({"v":1,"k":"ev","id":0,"op":"channel.script","b":{"view":3,"script":0}})",
     {"app.show();"}},
    {[](CWebChannel& channel) { channel.AnswerPageRequest(3, 7, std::string("a\0\xff", 3)); },
     R"({"v":1,"k":"rep","id":7,"op":"channel.page","b":{"view":3,"answer":0}})",
     {std::string("a\0\xff", 3)}},
    {AnswerWithDocument,
     R"({"v":1,"k":"rep","id":8,"op":"channel.document","b":{"view":3,"document":{
         "url":"https://example.org/app/","mimeType":"application/vnd.hbbtv.xhtml+xml",
         "charset":"utf-8","body":0,"setCookies":["a=b; Path=/","c=d"]}}})",
     {"<html/>"}},
    {[](CWebChannel& channel) { channel.AnswerDocumentRequest(3, 8, std::nullopt); },
     R"({"v":1,"k":"rep","id":8,"op":"channel.document","b":{"view":3}})",
     {}},
    {AnswerWithUnwritableDocument,
     R"({"v":1,"k":"rep","id":8,"op":"channel.document","b":{"view":3}})",
     {}},
    {[](CWebChannel& channel)
     { channel.AnswerResourceRequest(3, 9, WebResource{"text/html", "utf-8", "<p/>"}); },
     R"({"v":1,"k":"rep","id":9,"op":"channel.resource","b":{"view":3,"resource":{
         "mimeType":"text/html","charset":"utf-8","body":0,"noStore":false}}})",
     {"<p/>"}},
    {[](CWebChannel& channel)
     { channel.AnswerResourceRequest(3, 9, WebResource{"text/html", "utf-8", "<p/>", true}); },
     R"({"v":1,"k":"rep","id":9,"op":"channel.resource","b":{"view":3,"resource":{
         "mimeType":"text/html","charset":"utf-8","body":0,"noStore":true}}})",
     {"<p/>"}},
    {[](CWebChannel& channel) { channel.AnswerResourceRequest(3, 9, std::nullopt); },
     R"({"v":1,"k":"rep","id":9,"op":"channel.resource","b":{"view":3}})",
     {}},
};

struct IncomingCase
{
  std::string envelope;
  std::vector<std::string> bodies;
  std::string call;
  std::string reply;
};

const std::vector<IncomingCase> INCOMING = {
    {R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":true,"cdmFromKodi":true,"uplink":true,"videoToKodi":true,
        "audioToKodi":true,"contentRules":true,"product":"AppleWebKit/605.1.15"}})",
     {},
     "abilities WPE WebKit 2.54.5 AppleWebKit/605.1.15 true true true true true true",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":false,"cdmFromKodi":false,"uplink":false,"videoToKodi":false,
        "audioToKodi":false,"contentRules":false}})",
     {},
     "abilities WPE WebKit 2.54.5  false false false false false false",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"view.created","b":{"view":3}})", {}, "created 3", ""},
    {R"({"v":1,"k":"ev","id":0,"op":"view.video","b":{"view":3,"videoId":"page-3"}})",
     {},
     "video 3 page-3",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"view.unavailable","b":{"view":3,"reason":"no engine"}})",
     {},
     "unavailable 3 no engine",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"view.closed","b":{"view":3}})", {}, "closed 3", ""},
    {R"({"v":1,"k":"ev","id":0,"op":"view.exit","b":{"view":3}})", {}, "exit 3", ""},
    {R"({"v":1,"k":"ev","id":0,"op":"navigation.document","b":{"view":3,"url":"https://e.org/"}})",
     {},
     "new document 3 https://e.org/",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"navigation.url","b":{"view":3,"url":"https://e.org/#tv"}})",
     {},
     "url 3 https://e.org/#tv",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"navigation.title","b":{"view":3,"title":"Start"}})",
     {},
     "title 3 Start",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"navigation.state","b":{"view":3,"canGoBack":true,
        "canGoForward":false}})",
     {},
     "history 3 true false",
     ""},
    {R"({"v":1,"k":"req","id":7,"op":"channel.page","b":{"view":3,"body":1}})",
     {"unused", "ping"},
     "page 3 7 ping",
     ""},
    {R"({"v":1,"k":"req","id":8,"op":"channel.document","b":{"view":3,"url":"https://e.org/app",
        "mimeType":"application/vnd.hbbtv.xhtml+xml","cookies":"a=b"}})",
     {},
     "document 3 8 https://e.org/app application/vnd.hbbtv.xhtml+xml a=b",
     ""},
    {R"({"v":1,"k":"req","id":9,"op":"channel.resource","b":{"view":3,"url":"orb://player"}})",
     {},
     "resource 3 9 orb://player",
     ""},
    {R"({"v":1,"k":"req","id":10,"op":"input.key","b":{"view":3,"code":-5,"scancode":28,
        "sym":13,"mod":1,"unicode":13,"combination":false,"text":true,"down":true,
        "repeat":false}})",
     {},
     "key 3 -5 28 13 1 13 false true true false",
     R"({"v":1,"k":"rep","id":10,"op":"input.key","b":{"view":3,"target":"hold"}})"},
    {R"({"v":1,"k":"ev","id":0,"op":"input.held","b":{"view":3}})", {}, "held 3", ""},
    {R"({"v":1,"k":"ev","id":0,"op":"media.state","b":{"view":3,"video":true,"audio":false,
        "paused":false}})",
     {},
     "media 3 true false true",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"media.state","b":{"view":3,"video":false,"audio":true,
        "paused":true}})",
     {},
     "media 3 false true false",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"profile.cleared","b":{"profile":"webapp.test"}})",
     {},
     "cleared webapp.test",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"filter.prepared","b":{"name":"easylist","prepared":true}})",
     {},
     "filter list easylist true",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"filter.prepared","b":{"name":"easylist","prepared":false}})",
     {},
     "filter list easylist false",
     ""},
    {R"({"v":1,"k":"ev","id":0,"op":"filter.progress","b":{"name":"easylist","stage":"compile",
        "done":40,"total":57108}})",
     {},
     "compiling easylist 40/57108",
     ""},
    {R"({"v":1,"k":"req","id":11,"op":"filter.check","b":{"view":3,"url":"https://ads.example/a.js",
        "topUrl":"https://e.org/","mainFrame":false,"method":"GET","accept":"*/*","range":false,
        "ping":false}})",
     {},
     "check 3 https://ads.example/a.js https://e.org/ 16",
     R"({"v":1,"k":"rep","id":11,"op":"filter.check","b":{"view":3,"block":true,"style":""}})"},
    {R"({"v":1,"k":"req","id":13,"op":"filter.check","b":{"view":3,"url":"https://e.org/",
        "topUrl":"https://e.org/","mainFrame":true,"method":"GET","accept":"text/html",
        "range":false,"ping":false}})",
     {},
     "check 3 https://e.org/ https://e.org/ 1",
     R"({"v":1,"k":"rep","id":13,"op":"filter.check","b":{"view":3,"block":false,
         "style":".ad{display:none}"}})"},
};

const std::vector<std::string> INVALID = {
    "not json",
    "[1]",
    R"({"v":2,"k":"ev","id":0,"op":"view.created","b":{"view":3}})",
    R"({"k":"ev","id":0,"op":"view.created","b":{"view":3}})",
    R"({"v":1,"k":"ev","op":"view.created","b":{"view":3}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.created","b":[3]})",
    R"({"v":1,"k":"req","id":7,"op":"channel.page","b":{"view":3,"body":1}})",
    R"({"v":1,"k":"req","id":7,"op":"navigation.title","b":{"view":3}})",
    R"({"v":1,"k":"rep","id":7,"op":"channel.page","b":{"view":3,"answer":0}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.unavailable","b":{"view":3}})",
    R"({"v":1,"k":"ev","id":0,"op":"navigation.state","b":{"view":3,"canGoBack":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"navigation.title","b":{"view":3,"title":null}})",
    R"({"v":1,"k":"ev","id":0,"op":"media.state","b":{"view":3,"video":true,"audio":false}})",
    R"({"v":1,"k":"ev","id":0,"op":"filter.prepared","b":{"name":"easylist"}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":1,"cdmFromKodi":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"encryptedMedia":true,
        "cdmFromKodi":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":true,"cdmFromKodi":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":true,"cdmFromKodi":true,"uplink":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":true,"cdmFromKodi":true,"uplink":true,"videoToKodi":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "encryptedMedia":true,"cdmFromKodi":true,"uplink":true,"videoToKodi":true,
        "audioToKodi":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"engine.abilities","b":{"engine":"WPE WebKit 2.54.5",
        "product":true,"encryptedMedia":true,"cdmFromKodi":true,"uplink":true,"videoToKodi":true,
        "audioToKodi":true,"contentRules":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.created","b":{"view":0}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.created","b":{"view":-1}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.created","b":{"view":"3"}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.created","b":{"view":4294967296}})",
    R"({"v":1,"k":"req","id":10,"op":"input.key","b":{"view":3,"code":2147483648,"scancode":28,
        "sym":13,"mod":0,"unicode":0,"combination":false,"text":false,"down":true,
        "repeat":false}})",
    R"({"v":1,"k":"req","id":10,"op":"input.key","b":{"view":3,"code":1,"scancode":28,
        "sym":13,"mod":0,"unicode":65536,"combination":false,"text":false,"down":true,
        "repeat":false}})",
    R"({"v":1,"k":"req","id":10,"op":"input.key","b":{"view":3,"code":1,"scancode":28,
        "sym":13,"mod":0,"unicode":13,"combination":false,"down":true,"repeat":false}})",
    R"({"v":1,"k":"req","id":11,"op":"filter.check","b":{"view":3,"url":"https://e.org/",
        "topUrl":"https://e.org/","mainFrame":true,"method":"GET","accept":"text/html",
        "range":false}})",
    R"({"v":1,"k":"req","id":11,"op":"filter.check","b":{"view":3,"url":3,"topUrl":"https://e.org/",
        "mainFrame":true,"method":"GET","accept":"text/html","range":false,"ping":false}})",
};

const std::vector<std::string> IGNORED = {
    R"({"v":1,"k":"ev","id":0,"op":"navigation.progress","b":{"view":3,"percent":40}})",
    R"({"v":1,"k":"ev","id":0,"op":"view.open","b":{"view":3}})",
    R"({"v":1,"k":"ev","id":0,"op":"channel.page","b":{"view":3,"body":0}})",
    R"({"v":1,"k":"ev","id":0,"op":"channel.console","b":{"view":3,"message":"hi","error":true}})",
    R"({"v":1,"k":"ev","id":0,"op":"filter.check","b":{"view":3}})",
};

class TestWebChannelOutgoing : public testing::TestWithParam<OutgoingCase>
{
};

class TestWebChannelIncoming : public testing::TestWithParam<IncomingCase>
{
};

class TestWebChannelInvalid : public testing::TestWithParam<std::string>
{
};

class TestWebChannelIgnored : public testing::TestWithParam<std::string>
{
};

} // namespace

TEST_P(TestWebChannelOutgoing, WritesTheOperation)
{
  CRecordingTransport transport;
  CWebChannel channel(transport);

  GetParam().call(channel);

  ASSERT_EQ(transport.m_sent.size(), 1u);
  ExpectSent(transport.m_sent[0], GetParam().envelope, GetParam().bodies);
}

INSTANTIATE_TEST_SUITE_P(WebChannel, TestWebChannelOutgoing, testing::ValuesIn(OUTGOING));

TEST_P(TestWebChannelIncoming, CallsTheObserver)
{
  CRecordingTransport transport;
  CRecordingObserver observer;
  CWebChannel channel(transport);

  EXPECT_TRUE(channel.Receive(Message(GetParam().envelope, GetParam().bodies), observer));

  EXPECT_EQ(observer.m_calls, std::vector<std::string>{GetParam().call});
  if (GetParam().reply.empty())
  {
    EXPECT_TRUE(transport.m_sent.empty());
    return;
  }
  ASSERT_EQ(transport.m_sent.size(), 1u);
  ExpectSent(transport.m_sent[0], GetParam().reply, {});
}

INSTANTIATE_TEST_SUITE_P(WebChannel, TestWebChannelIncoming, testing::ValuesIn(INCOMING));

TEST_P(TestWebChannelInvalid, EndsTheConnection)
{
  CRecordingTransport transport;
  CRecordingObserver observer;
  CWebChannel channel(transport);

  EXPECT_FALSE(channel.Receive(Message(GetParam(), {"x"}), observer));

  EXPECT_TRUE(observer.m_calls.empty());
  EXPECT_TRUE(transport.m_sent.empty());
}

INSTANTIATE_TEST_SUITE_P(WebChannel, TestWebChannelInvalid, testing::ValuesIn(INVALID));

TEST_P(TestWebChannelIgnored, KeepsTheConnection)
{
  CRecordingTransport transport;
  CRecordingObserver observer;
  CWebChannel channel(transport);

  EXPECT_TRUE(channel.Receive(Message(GetParam(), {"x"}), observer));

  EXPECT_TRUE(observer.m_calls.empty());
  EXPECT_TRUE(transport.m_sent.empty());
}

INSTANTIATE_TEST_SUITE_P(WebChannel, TestWebChannelIgnored, testing::ValuesIn(IGNORED));

TEST(TestWebChannel, AnswersFromInsideTheRequest)
{
  CRecordingTransport transport;
  CRecordingObserver observer;
  CWebChannel channel(transport);
  observer.m_channel = &channel;
  observer.m_pageAnswer = std::string("\0pong", 5);

  EXPECT_TRUE(channel.Receive(
      Message(R"({"v":1,"k":"req","id":12,"op":"channel.page","b":{"view":3,"body":0}})",
              {std::string("p\0ng", 4)}),
      observer));

  EXPECT_EQ(observer.m_calls, std::vector<std::string>{"page 3 12 " + std::string("p\0ng", 4)});
  ASSERT_EQ(transport.m_sent.size(), 1u);
  ExpectSent(transport.m_sent[0],
             R"({"v":1,"k":"rep","id":12,"op":"channel.page","b":{"view":3,"answer":0}})",
             {std::string("\0pong", 5)});
}

TEST(TestWebChannel, EngineReadyCallsTheObserver)
{
  CRecordingTransport transport;
  CRecordingObserver observer;
  CWebChannel channel(transport);

  EXPECT_TRUE(channel.Receive(Message(R"({"v":1,"k":"ev","id":0,"op":"engine.ready","b":{}})", {}),
                              observer));

  EXPECT_EQ(observer.m_calls, std::vector<std::string>{"ready"});
}
