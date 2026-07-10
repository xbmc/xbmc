/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file GUIFontManager.h
\brief
*/

#include "IMsgTargetCallback.h"
#include "threads/CriticalSection.h"
#include "threads/SingleLock.h"
#include "utils/ColorUtils.h"
#include "utils/GlobalsHandling.h"
#include "windowing/GraphicContext.h"

#include <memory>
#include <set>
#include <utility>
#include <vector>

// Forward
namespace ADDON
{
struct AddonEvent;
}
class CGUIFont;
class CGUIFontTTF;
class CWinSystemBase;
class CXBMCTinyXML;
class TiXmlNode;
class CSetting;
struct StringSettingOption;

struct OrigFontInfo
{
  int size;
  float aspect;
  std::string fontFilePath;
  std::string fileName;
  RESOLUTION_INFO sourceRes;
  bool preserveAspect;
  bool border;
};

/*!
 \brief A loaded font together with the info needed to re-rasterise it.

 These were two index-aligned vectors. Anything that erased from one without
 erasing the other silently paired every later font with its neighbour's info,
 so keep them in one entry and the misalignment cannot be expressed.
 */
struct FontEntry
{
  std::unique_ptr<CGUIFont> font;
  OrigFontInfo origInfo;
};

struct FontMetadata
{
  FontMetadata(const std::string& filename, const std::set<std::string>& familyNames)
    : m_filename{filename},
      m_familyNames{familyNames}
  {
  }

  std::string m_filename;
  std::set<std::string> m_familyNames;
};

/*!
 \ingroup textures
 \brief
 */
class GUIFontManager : public IMsgTargetCallback
{
public:
  GUIFontManager();
  ~GUIFontManager() override;

  /*!
   *  \brief Initialize the font manager.
   *  Checks that fonts cache are up to date, otherwise update it.
   */
  void Initialize();

  bool IsUpdating() const { return m_critSection.IsLocked(); }

  bool OnMessage(CGUIMessage& message) override;

  void Unload(const std::string& strFontName);
  void LoadFonts(const std::string& fontSet);
  CGUIFont* LoadTTF(const std::string& strFontName,
                    const std::string& strFilename,
                    KODI::UTILS::COLOR::Color textColor,
                    KODI::UTILS::COLOR::Color shadowColor,
                    const int iSize,
                    const int iStyle,
                    bool border = false,
                    float lineSpacing = 1.0f,
                    float aspect = 1.0f,
                    const RESOLUTION_INFO* res = nullptr,
                    bool preserveAspect = false);
  CGUIFont* GetFont(const std::string& strFontName, bool fallback = true);

  /*! \brief return a default font
   \param border whether the font should be a font with an outline
   \return the font. `nullptr` if no default font can be found.
   */
  CGUIFont* GetDefaultFont(bool border = false);

  void Clear();
  void FreeFontFile(CGUIFontTTF* pFont);

  static void SettingOptionsFontsFiller(const std::shared_ptr<const CSetting>& setting,
                                        std::vector<StringSettingOption>& list,
                                        std::string& current);

  /*!
   * \brief Get the list of user fonts as family names from cache
   * \return The list of available fonts family names
   */
  std::vector<std::string> GetUserFontsFamilyNames();

  /*!
   * \brief The aspect a font that stretches with the interface is rasterised at
   * \param aspect The font's own aspect
   * \param sourceRes The skin resolution the font is declared in
   * \param scaleX, scaleY The skin to screen scaling, as GetGUIScaling() gives it
   */
  static float StretchedFontAspect(float aspect,
                                   const RESOLUTION_INFO& sourceRes,
                                   float scaleX,
                                   float scaleY);

protected:
  void ReloadTTFFonts();
  void ReloadFontEntry(CWinSystemBase& winSystem, FontEntry& entry);
  static std::string MakeFontIdent(const std::string& fileName,
                                   float size,
                                   float aspect,
                                   bool border);
  static void RescaleFontSizeAndAspect(CGraphicContext& context,
                                       float* size,
                                       float* aspect,
                                       const RESOLUTION_INFO& sourceRes,
                                       bool preserveAspect);
  void LoadFonts(const TiXmlNode* fontNode);
  CGUIFontTTF* GetFontFile(const std::string& fontIdent);
  static void GetStyle(const TiXmlNode* fontNode, int& iStyle);

  std::vector<FontEntry> m_fonts;
  std::vector<std::unique_ptr<CGUIFontTTF>> m_vecFontFiles;
  RESOLUTION_INFO m_skinResolution;
  bool m_canReload{true};

private:
  void LoadUserFonts();
  //! \param resolveIncludes run the active skin's include resolver over the file; never
  //! for an add-on's Font.xml, whose includes would mutate the skin's global state
  bool LoadFontsFromFile(const std::string& fontsetFilePath,
                         const std::string& fontSet,
                         std::string& firstFontset,
                         bool resolveIncludes);
  //! \brief Merge in fonts declared by enabled RESOURCE_FONT add-ons; the skin's win
  void LoadAddonFonts(const std::string& fontSet);

  void OnAddonEvent(const ADDON::AddonEvent& event);

  mutable CCriticalSection m_critSection;
  bool m_addonEventsSubscribed{false};
  std::set<std::string> m_addonFontIds;
  std::vector<FontMetadata> m_userFontsCache;
};

/*!
 \ingroup textures
 \brief
 */
XBMC_GLOBAL_REF(GUIFontManager, g_fontManager);
#define g_fontManager XBMC_GLOBAL_USE(GUIFontManager)
