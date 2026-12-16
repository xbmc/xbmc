/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

class CWebSocket;

class CWebSocketManager
{
public:
  /*!
   * \brief Try to resolve a websocket upgrade from the bytes received so far.
   *
   * \param incomplete set when the request needs more bytes before it can be
   *        resolved; the caller should keep the bytes and call again with more
   */
  static CWebSocket* Handle(const char* data,
                            unsigned int length,
                            std::string& response,
                            bool& incomplete);
};
