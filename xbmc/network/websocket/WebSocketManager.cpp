/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebSocketManager.h"

#include "WebSocket.h"
#include "WebSocketV13.h"
#include "WebSocketV8.h"
#include "utils/HttpParser.h"
#include "utils/HttpResponse.h"
#include "utils/log.h"

#include <algorithm>
#include <cstring>
#include <string>

#define WS_HTTP_METHOD          "GET"
#define WS_HTTP_TAG             "HTTP/"
#define WS_SUPPORTED_VERSIONS   "8, 13"

#define WS_HEADER_VERSION       "Sec-WebSocket-Version"
#define WS_HEADER_VERSION_LC    "sec-websocket-version"     // "Sec-WebSocket-Version"

CWebSocket* CWebSocketManager::Handle(const char* data,
                                      unsigned int length,
                                      std::string& response,
                                      bool& incomplete)
{
  incomplete = false;

  if (data == NULL || length <= 0)
    return NULL;

  const char* first = data;
  const char* const last = data + length;
  while (first != last && (*first == ' ' || *first == '\t' || *first == '\r' || *first == '\n'))
    ++first;

  // A JSON-RPC payload can parse as HTTP once other bytes accumulate ahead of
  // it, so the check must run before the parser sees the bytes: a '{' or '['
  // before the first space proves the bytes are no request, because an HTTP
  // method ends at that space and never contains either one
  const char* const methodEnd = std::find(first, last, ' ');
  if (std::any_of(first, methodEnd, [](char c) { return c == '{' || c == '['; }))
  {
    response.clear();
    return NULL;
  }

  HttpParser header;
  HttpParser::status_t status = header.addBytes(data, length);
  switch (status)
  {
    case HttpParser::Error:
      response.clear();
      return NULL;

    case HttpParser::Incomplete:
    {
      // Hold only bytes that can still become a request: whitespace alone, or
      // a method still being typed — everything up to the first space must be
      // uppercase. Anything else goes to the JSON-RPC parser, which skips
      // bytes before the first '{' or '['.
      bool plausible = true;
      for (const char* c = first; c != methodEnd; ++c)
        plausible &= *c >= 'A' && *c <= 'Z';
      if (!plausible)
      {
        response.clear();
        return NULL;
      }
      incomplete = true;
      response.clear();
      return NULL;
    }

    case HttpParser::Done:
    default:
      break;
  }

  // There must be a "Sec-WebSocket-Version" header
  const char* value = header.getValue(WS_HEADER_VERSION_LC);
  if (value == NULL)
  {
    CLog::Log(LOGINFO, "WebSocket: missing Sec-WebSocket-Version");
    CHttpResponse httpResponse(HTTP::Get, HTTP::BadRequest, HTTP::Version1_1);
    response = httpResponse.Create();

    return NULL;
  }

  CWebSocket *websocket = NULL;
  if (strncmp(value, "8", 1) == 0)
    websocket = new CWebSocketV8();
  else if (strncmp(value, "13", 2) == 0)
    websocket = new CWebSocketV13();

  if (websocket == NULL)
  {
    CLog::Log(LOGINFO, "WebSocket: Unsupported Sec-WebSocket-Version {}", value);
    CHttpResponse httpResponse(HTTP::Get, HTTP::UpgradeRequired, HTTP::Version1_1);
    httpResponse.AddHeader(WS_HEADER_VERSION, WS_SUPPORTED_VERSIONS);
    response = httpResponse.Create();

    return NULL;
  }

  if (websocket->Handshake(data, length, response))
    return websocket;

  if (response.empty())
  {
    CHttpResponse httpResponse(HTTP::Get, HTTP::BadRequest, HTTP::Version1_1);
    httpResponse.AddHeader("Content-Length", "0");
    response = httpResponse.Create();
  }

  delete websocket;
  return NULL;
}
