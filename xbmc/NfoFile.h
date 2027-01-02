/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// NfoFile.h: interface for the CNfoFile class.
//
//////////////////////////////////////////////////////////////////////

#include "InfoScanner.h"
#include "URL.h"
#include "addons/Scraper.h"
#include "filesystem/StackDirectory.h"
#include "utils/XBMCTinyXML.h"

#include <string>
#include <utility>
#include <vector>

namespace ADDON
{
enum class AddonType;
}

class CNfoFile
{
public:
  virtual ~CNfoFile() { Close(); }

  CInfoScanner::InfoType Create(const std::string& nfoPath, const ADDON::ScraperPtr& info);

  /*! \brief Read an nfo's text, as Create() reads the file's, where no file holds it.
   As a video file's tags hold an nfo, or a url alone. The text is classified and searched for the
   scraper's url, as a file's is, and nothing is loaded.
   \param text the nfo's text
   \param info the scraper to read it for
   \return what the text holds, NONE without a scraper or a text
   */
  CInfoScanner::InfoType CreateFromText(const std::string& text, const ADDON::ScraperPtr& info);

  /*! \brief Parse the already loaded document's nth <movie> element.
   Only valid after a successful Create(), and only for movie documents - nothing else can hold
   more than one entry.
   \param index 1-based index of the <movie> element to parse
   \return the parse result, NONE if the document holds no such element
   */
  CInfoScanner::InfoType Reparse(int index);

  template<class T>
  bool GetDetails(T& details, const char* document = nullptr, bool prioritise = false) const
  {
    if (document)
    {
      CXBMCTinyXML doc;
      doc.Parse(document, TIXML_ENCODING_UNKNOWN);
      return details.Load(doc.RootElement(), true, prioritise);
    }

    const TiXmlElement* root = GetRootElement();
    if (!root)
      return false;

    return details.Load(root, true, prioritise);
  }

  void Close();
  void SetScraperInfo(ADDON::ScraperPtr info) { m_info = std::move(info); }
  ADDON::ScraperPtr GetScraperInfo() { return m_info; }
  const CScraperUrl &ScraperUrl() const { return m_scurl; }

  /*! \brief The bluray playlist or dvd title given by a <playlist> element, if any.
   Read from the same (indexed) element as GetDetails(), so multi-version nfos give the playlist
   belonging to the version that was parsed.
   \return its number, or -1 if the nfo does not specify one
   */
  int GetBlurayPlaylist() const;

  /*! \brief The parts of a stack given by a <stack> element, if any.
   Read from the same (indexed) element as GetDetails().
   \return the parts, empty if the nfo does not describe a stack
   */
  std::vector<XFILE::StackPartPlaylist> GetStackParts() const;

private:
  CInfoScanner::InfoType TryParsing(ADDON::AddonType addonType) const;
  CInfoScanner::InfoType TryParsing(const CURL& nfoPath, ADDON::ContentType contentType);
  CInfoScanner::InfoType TryParsingDocument(ADDON::ContentType contentType);
  CInfoScanner::InfoType SearchNfoForScraperUrls(CInfoScanner::InfoType parseResult,
                                                 const ADDON::ScraperPtr& info);
  bool SeekToMovieIndex(int index);

  // Returns the element of m_doc at m_headPos, parsed once: of several movies, that one alone
  const TiXmlElement* GetRootElement() const;

  std::string m_doc;
  size_t m_headPos = 0;
  ADDON::AddonType m_addonType{};
  ADDON::ScraperPtr m_info;
  CScraperUrl m_scurl;

  mutable CXBMCTinyXML m_xmlDoc;
  mutable bool m_xmlParsed = false;

  int Load(const CURL&);
};
