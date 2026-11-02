/*
 *  Copyright (C) 2024-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Artwork.h"
#include "utils/IArchivable.h"
#include "utils/ISerializable.h"

#include <string>
#include <string_view>

class TiXmlElement;

namespace tinyxml2
{
class XMLElement;
class XMLNode;
} // namespace tinyxml2

class CSetInfoTag : public IArchivable, public ISerializable
{
public:
  CSetInfoTag() { Reset(); }
  void Reset();
  /* \brief Load information to a setinfotag from an XML element

   \param element    the root XML element to parse.
   \param append     whether information should be added to the existing tag, or whether it should be reset first.
   \param prioritise if appending, whether additive tags should be prioritised (i.e. replace or prepend) over existing values. Defaults to false.

   \sa ParseNative
   */
  bool Load(const TiXmlElement* element, bool append = false, bool prioritise = false);
  bool IsEmpty() const;

  int GetID() const { return m_id; }
  void SetID(int setId) { m_id = setId; }

  void SetOverview(std::string_view overview);
  bool HasOverview() const { return !m_overview.empty(); }
  const std::string& GetOverview() const { return m_overview; }
  bool GetUpdateSetOverview() const { return m_updateSetOverview; }

  void SetTitle(std::string_view title);
  bool HasTitle() const { return !m_title.empty(); }
  const std::string& GetTitle() const { return m_title; }

  void SetOriginalTitle(std::string_view title);
  bool HasOriginalTitle() const { return !m_originalTitle.empty(); }
  const std::string& GetOriginalTitle() const { return m_originalTitle; }

  void SetSortTitle(std::string_view title);
  bool HasSortTitle() const { return !m_sortTitle.empty(); }
  const std::string& GetSortTitle() const { return m_sortTitle; }

  void SetArt(const KODI::ART::Artwork& art);
  bool HasArt() const { return !m_art.empty(); }
  const KODI::ART::Artwork& GetArt() const { return m_art; }

  void Merge(const CSetInfoTag& other);
  bool Save(tinyxml2::XMLNode* node,
            const std::string& tag,
            const tinyxml2::XMLElement* additionalNode = nullptr) const;
  void Archive(CArchive& ar) override;
  void Serialize(CVariant& value) const override;

private:
  friend struct CSetInfoTagOffsets;

  std::string m_title; // Title of the movie set
  std::string m_originalTitle; // Original title of movie set (from scraper)
  std::string m_sortTitle; // Title used to sort the movie set in the library
  std::string m_overview; // Overview/description of the movie set
  KODI::ART::Artwork m_art; // Art information
  int m_id{-1}; // ID of movie set in database

  bool m_updateSetOverview{false}; // If overview has been set

  /* \brief Parse our native XML format for video info.
   See Load for a description of the available tag types.

   \param element    the root XML element to parse.
   \sa Load
   */
  void ParseNative(const TiXmlElement* set);
};
