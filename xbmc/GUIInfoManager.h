/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoProviders.h"
#include "interfaces/info/InfoBool.h"
#include "interfaces/info/SkinVariable.h"
#include "messaging/IMessageTarget.h"
#include "threads/CriticalSection.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class CFileItem;
class CVideoInfoTag;

class CGUIListItem;

namespace KODI::GAME
{
class CGameInfoTag;
}
namespace KODI::GUILIB::GUIINFO
{
class IGUIInfoProvider;
} // namespace KODI::GUILIB::GUIINFO
namespace INFO
{
class InfoSingle;
}
namespace MUSIC_INFO
{
class CMusicInfoTag;
}

/*!
 \ingroup strings
 \brief
 */
class CGUIInfoManager : public KODI::MESSAGING::IMessageTarget
{
public:
  CGUIInfoManager(void);
  ~CGUIInfoManager(void) override;

  void Initialize();

  void Clear();
  void ResetCache();

  /*! \brief Keep the item a default ListItem lookup returns now, for other threads to read.
   Call it on the app thread, or while holding the frame move guard, after a change and
   before another thread is told about it.
   */
  void PublishCurrentListItem();
  /*! \brief Get the item kept by PublishCurrentListItem(), from any thread.
   \return false if no item was kept yet
   */
  bool GetPublishedListItem(std::shared_ptr<CGUIListItem>& item) const;

  // KODI::MESSAGING::IMessageTarget implementation
  int GetMessageMask() override;
  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* pMsg) override;

  /*! \brief Register a boolean condition/expression
   This routine allows controls or other clients of the info manager to register
   to receive updates of particular expressions, in a particular context (currently windows).

   In the future, it will allow clients to receive pushed callbacks when the expression changes.

   \param expression the boolean condition or expression
   \param context the context window
   \return an identifier used to reference this expression
   */
  INFO::InfoPtr Register(const std::string& expression, int context = 0);

  /*! \brief Unregister a boolean condition/expression
   * This routine allows controls or other clients of the info manager to unregister a previously registered
   * boolean condition/expression
   \param expression the boolean condition or expression
   */
  void UnRegister(const INFO::InfoPtr& expression);

  /// \brief iterates through boolean conditions and compares their stored values to current values. Returns true if any condition changed value.
  bool ConditionsChangedValues(const std::map<INFO::InfoPtr, bool>& map) const;

  /*! \brief Evaluate a boolean expression
   \param expression the expression to evaluate
   \param context the context in which to evaluate the expression (currently windows)
   \return the value of the evaluated expression.
   \sa Register
   */
  bool EvaluateBool(const std::string& expression,
                    int context,
                    const std::shared_ptr<CGUIListItem>& item = nullptr);

  int TranslateString(const std::string& strCondition);
  int TranslateSingleString(const std::string& strCondition, bool& listItemDependent);

  std::string GetLabel(int info, int contextWindow, std::string* fallback = nullptr) const;
  std::string GetImage(int info, int contextWindow, std::string* fallback = nullptr);
  bool GetInt(int& value, int info, int contextWindow, const CGUIListItem* item = nullptr) const;
  bool GetBool(int condition, int contextWindow, const CGUIListItem* item = nullptr);

  std::string GetItemLabel(const CFileItem* item,
                           int contextWindow,
                           int info,
                           std::string* fallback = nullptr) const;
  std::string GetItemImage(const CGUIListItem* item,
                           int contextWindow,
                           int info,
                           std::string* fallback = nullptr) const;
  /*! \brief Get integer value of info.
   \param value int reference to pass value of given info
   \param info id of info
   \param context the context in which to evaluate the expression (currently windows)
   \param item optional listitem if want to get listitem related int
   \return true if given info was handled
   \sa GetItemInt, GetMultiInfoInt
   */
  bool GetItemInt(int& value, const CGUIListItem* item, int contextWindow, int info) const;
  bool GetItemBool(const CGUIListItem* item, int contextWindow, int condition) const;

  /*! \brief Set currently playing file item
   */
  void SetCurrentItem(const CFileItem& item);
  void ResetCurrentItem();
  void UpdateCurrentItem(const CFileItem& item, bool replaceLabels = true);

  // Current song stuff
  void SetCurrentAlbumThumb(const std::string& thumbFileName);
  const MUSIC_INFO::CMusicInfoTag* GetCurrentSongTag() const;

  // Current video stuff
  const CVideoInfoTag* GetCurrentMovieTag() const;

  // Current game stuff
  const KODI::GAME::CGameInfoTag* GetCurrentGameTag() const;

  void UpdateAVInfo() const;

  int RegisterSkinVariableString(const INFO::CSkinVariableString* info);
  int TranslateSkinVariableString(const std::string& name, int context);

  /*! \brief register a guiinfo provider
   \param the guiinfo provider to register
   */
  void RegisterInfoProvider(KODI::GUILIB::GUIINFO::IGUIInfoProvider* provider);

  /*! \brief unregister a guiinfo provider
   \param the guiinfo provider to unregister
   */
  void UnregisterInfoProvider(KODI::GUILIB::GUIINFO::IGUIInfoProvider* provider);

  /*! \brief get access to the registered guiinfo providers
   \return the guiinfo providers
   */
  KODI::GUILIB::GUIINFO::CGUIInfoProviders& GetInfoProviders() { return m_infoProviders; }

private:
  /*! \brief class for holding information on properties
   */
  class Property
  {
  public:
    Property(const std::string& property, const std::string& parameters);

    const std::string& Name() const { return m_name; }

    const std::string& param(size_t n = 0) const;
    unsigned int num_params() const;

  private:
    std::string m_name;
    std::vector<std::string> params;
  };

  /*! \brief Split an info string into it's constituent parts and parameters
   Format is:

     info1(params1).info2(params2).info3(params3) ...

   where the parameters are an optional comma separated parameter list.

   \param infoString the original string
   \param info the resulting pairs of info and parameters.
   */
  void SplitInfoString(const std::string& infoString, std::vector<Property>& info) const;

  int TranslateSingleString(const std::string& strCondition);
  int TranslateListItem(const Property& cat, const Property& prop, int id, bool container);
  int TranslateMusicPlayerString(std::string_view info) const;
  int TranslateVideoPlayerString(std::string_view info) const;
  int TranslatePlayerString(std::string_view info) const;
  static TIME_FORMAT TranslateTimeFormat(const std::string& format);

  std::string GetMultiInfoLabel(const KODI::GUILIB::GUIINFO::CGUIInfo& info,
                                int contextWindow,
                                std::string* fallback = nullptr) const;
  bool GetMultiInfoInt(int& value,
                       const KODI::GUILIB::GUIINFO::CGUIInfo& info,
                       int contextWindow,
                       const CGUIListItem* item) const;
  bool GetMultiInfoBool(const KODI::GUILIB::GUIINFO::CGUIInfo& info,
                        int contextWindow,
                        const CGUIListItem* item);

  std::string GetMultiInfoItemLabel(const CFileItem* item,
                                    int contextWindow,
                                    const KODI::GUILIB::GUIINFO::CGUIInfo& info,
                                    std::string* fallback = nullptr) const;
  std::string GetMultiInfoItemImage(const CFileItem* item,
                                    int contextWindow,
                                    const KODI::GUILIB::GUIINFO::CGUIInfo& info,
                                    std::string* fallback = nullptr) const;

  std::string GetSkinVariableString(int info,
                                    int contextWindow,
                                    bool preferImage = false,
                                    const CGUIListItem* item = nullptr) const;

  int AddMultiInfo(const KODI::GUILIB::GUIINFO::CGUIInfo& info);

  /*!
   \brief One registered multi-info block, by value.

   A reference into m_multiInfo cannot be held: any thread translating an info
   string it has not seen before appends to the vector, and the reallocation
   that follows frees what the reference points at. Callers get a copy taken
   under the lock instead.
   */
  KODI::GUILIB::GUIINFO::CGUIInfo GetMultiInfo(int id) const;

  /*!
   \brief The info number of one registered multi-info block.

   For callers that resolve an id and want nothing else from the block, which
   would otherwise copy its strings once per step of the chain.
   */
  int GetMultiInfoValue(int id) const;

  int ResolveMultiInfo(int info) const;
  bool IsListItemInfo(int info) const;

  void SetCurrentSongTag(const MUSIC_INFO::CMusicInfoTag& tag);
  void SetCurrentVideoTag(const CVideoInfoTag& tag);

  // Vector of multiple information mapped to a single integer lookup
  std::vector<KODI::GUILIB::GUIINFO::CGUIInfo> m_multiInfo;
  // The id of each entry of m_multiInfo, so that adding one needn't search the vector
  std::unordered_map<KODI::GUILIB::GUIINFO::CGUIInfo, int, KODI::GUILIB::GUIINFO::CGUIInfo::Hash>
      m_multiInfoIds;
  mutable CCriticalSection m_critMultiInfo;

  mutable CCriticalSection m_publishedItemSection;
  std::shared_ptr<CGUIListItem> m_publishedItem;
  bool m_listItemPublished = false;

  // Current playing stuff
  std::unique_ptr<CFileItem> m_currentFile;

  using INFOBOOLTYPE =
      std::set<INFO::InfoPtr, bool (*)(const INFO::InfoPtr&, const INFO::InfoPtr&)>;

  static bool InfoBoolComparator(const INFO::InfoPtr& right, const INFO::InfoPtr& left)
  {
    return *right < *left;
  }

  INFOBOOLTYPE m_bools{&CGUIInfoManager::InfoBoolComparator};
  unsigned int m_refreshCounter = 0;
  std::vector<std::shared_ptr<const INFO::CSkinVariableString>> m_skinVariableStrings;

  mutable CCriticalSection m_critInfo;

  KODI::GUILIB::GUIINFO::CGUIInfoProviders m_infoProviders;
};
