/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIFontParsing.h"

#include "GUIControlFactory.h"
#include "utils/StringUtils.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"

#include <string>
#include <utility>
#include <vector>

int ParseFontStyle(const tinyxml2::XMLNode* fontNode)
{
  int iStyle = FONT_STYLE_NORMAL;
  std::string style;
  if (XMLUtils::GetString(fontNode, "style", style))
  {
    std::vector<std::string> styles = StringUtils::Tokenize(style, " ");
    for (const std::string& i : styles)
    {
      if (i == "bold")
        iStyle |= FONT_STYLE_BOLD;
      else if (i == "italics")
        iStyle |= FONT_STYLE_ITALICS;
      else if (i == "bolditalics") // backward compatibility
        iStyle |= (FONT_STYLE_BOLD | FONT_STYLE_ITALICS);
      else if (i == "uppercase")
        iStyle |= FONT_STYLE_UPPERCASE;
      else if (i == "lowercase")
        iStyle |= FONT_STYLE_LOWERCASE;
      else if (i == "capitalize")
        iStyle |= FONT_STYLE_CAPITALIZE;
      else if (i == "lighten")
        iStyle |= FONT_STYLE_LIGHT;
    }
  }

  return iStyle;
}

std::vector<FontDefinition> ParseFontSet(const tinyxml2::XMLNode* firstFontNode)
{
  std::vector<FontDefinition> definitions;

  for (const tinyxml2::XMLNode* fontNode = firstFontNode; fontNode;
       fontNode = fontNode->NextSiblingElement("font"))
  {
    FontDefinition def;

    XMLUtils::GetString(fontNode, "name", def.name);
    XMLUtils::GetInt(fontNode, "size", def.size);
    XMLUtils::GetFloat(fontNode, "linespacing", def.lineSpacing);
    XMLUtils::GetFloat(fontNode, "aspect", def.aspect);
    CGUIControlFactory::GetColor(fontNode, "shadow", def.shadowColor);
    CGUIControlFactory::GetColor(fontNode, "color", def.textColor);
    XMLUtils::GetString(fontNode, "filename", def.fileName);
    def.style = ParseFontStyle(fontNode);

    // <filename> is not checked here: an addon font scope ignores it and uses
    // the skin's typeface, and the global loader rejects what it cannot load.
    if (def.name.empty())
    {
      CLog::LogF(LOGDEBUG, "Skipping font entry with no name, filename '{}'",
                 EscapeFontName(def.fileName));
      continue;
    }

    definitions.emplace_back(std::move(def));
  }

  return definitions;
}

int StripIncludes(tinyxml2::XMLElement* rootElement)
{
  if (!rootElement)
    return 0;

  int removed = 0;
  tinyxml2::XMLElement* include = rootElement->FirstChildElement("include");
  while (include)
  {
    tinyxml2::XMLElement* next = include->NextSiblingElement("include");
    CLog::LogF(LOGWARNING, "Ignoring <include> in addon font definition");
    rootElement->DeleteChild(include);
    ++removed;
    include = next;
  }

  return removed;
}

std::string EscapeFontName(const std::string& name)
{
  constexpr size_t MAX_LOGGED_NAME = 128;

  std::string escaped;
  escaped.reserve(name.size());

  for (const char c : name)
  {
    switch (c)
    {
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        escaped += c;
        break;
    }

    if (escaped.size() >= MAX_LOGGED_NAME)
      break;
  }

  if (escaped.size() > MAX_LOGGED_NAME)
    escaped.resize(MAX_LOGGED_NAME);

  return escaped;
}
