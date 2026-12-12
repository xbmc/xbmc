/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file guiImage.h
\brief
*/

#include "GUIControl.h"
#include "GUITexture.h"
#include "ImageSettings.h"
#include "guilib/guiinfo/GUIInfoLabel.h"

#include <optional>
#include <vector>

/*!
 \ingroup controls
 \brief
 */

class CGUIImage : public CGUIControl
{
public:
  class CFadingTexture
  {
  public:
    CFadingTexture(const CGUITexture* texture, unsigned int fadeTime, bool stale = false)
    {
      // create a copy of our texture, and allocate resources
      m_texture.reset(texture->Clone());
      m_texture->AllocResources();
      m_fadeTime = fadeTime;
      m_stale = stale;
    };
    ~CFadingTexture()
    {
      m_texture->FreeResources();
    };

    std::unique_ptr<CGUITexture> m_texture; ///< texture to fade out
    unsigned int m_fadeTime; ///< time left to fade out (ms)
    bool m_stale; ///< Fade out even while the current texture is not ready.

  private:
    CFadingTexture(const CFadingTexture&) = delete;
    CFadingTexture& operator=(const CFadingTexture&) = delete;
  };

  CGUIImage(int parentID, int controlID, float posX, float posY, float width, float height, const CTextureInfo& texture);
  CGUIImage(const CGUIImage &left);
  ~CGUIImage(void) override;
  CGUIImage* Clone() const override { return new CGUIImage(*this); }

  void Process(unsigned int currentTime, CDirtyRegionList &dirtyregions) override;
  void Render() override;
  void UpdateVisibility(const CGUIListItem *item = NULL) override;
  bool OnAction(const CAction &action) override ;
  bool OnMessage(CGUIMessage& message) override;
  void AllocResources() override;
  void FreeResources(bool immediately = false) override;
  void DynamicResourceAlloc(bool bOnOff) override;
  bool IsDynamicallyAllocated() override { return m_bDynamicResourceAlloc; }
  void SetInvalid() override;
  bool CanFocus() const override;
  void UpdateInfo(const CGUIListItem *item = NULL) override;

  virtual void SetInfo(const KODI::GUILIB::GUIINFO::CGUIInfoLabel &info);
  virtual void SetFileName(const std::string& strFileName, bool setConstant = false, const bool useCache = true);
  virtual void SetAspectRatio(const CAspectRatio &aspect);
  virtual void SetScalingMethod(TEXTURE_SCALING scalingMethod);
  virtual void SetDiffuseScalingMethod(TEXTURE_SCALING scalingMethod);
  void SetWidth(float width) override;
  void SetHeight(float height) override;
  void SetPosition(float posX, float posY) override;
  std::string GetDescription() const override;
  void SetCrossFade(unsigned int time);
  void SetImageFilter(const KODI::GUILIB::GUIINFO::CGUIInfoLabel& imageFilter);
  void SetDiffuseFilter(const KODI::GUILIB::GUIINFO::CGUIInfoLabel& diffuseFilter);

  const std::string& GetFileName() const;
  float GetTextureWidth() const;
  float GetTextureHeight() const;

  CRect CalcRenderRegion() const override;

#ifdef _DEBUG
  void DumpTextureUse() override;
#endif
protected:
  virtual void AllocateOnDemand();
  virtual void FreeTextures(bool immediately = false);
  void FreeResourcesButNotAnims();
  unsigned char GetFadeLevel(unsigned int time) const;
  std::string GetFallback(const std::string& currentName) const;
  void ProcessState();
  void ProcessAllocation();
  void ProcessInstantTransition();
  void StartFadeTransition();
  void FadeOutCurrent(bool stale = false);
  void ProcessStaleTexture(unsigned int currentTime);
  void ProcessFades(unsigned int currentTime, unsigned int frameTime);
  bool ProcessFading(CFadingTexture& texture, unsigned int frameTime, unsigned int currentTime);

  /*!
   * \brief Update the diffuse color based on the current item infos
   * \param item the item to for info resolution
  */
  void UpdateDiffuseColor(const CGUIListItem* item);

  void UpdateImageFilter(KODI::GUILIB::IMAGE_FILTER imageFilter);
  void UpdateDiffuseFilter(KODI::GUILIB::IMAGE_FILTER diffuseFilter);

  bool m_bDynamicResourceAlloc;

  // border + conditional info
  CTextureInfo m_image;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_info;

  bool m_isTransitioning{false};
  bool m_hasNewStagingTexture{false};
  bool m_useCacheStaging{true};

  std::unique_ptr<CGUITexture> m_textureCurrent;
  std::unique_ptr<CGUITexture> m_textureNext;

  // bounded, so fast image changes can't pile up textures
  static constexpr size_t MAX_FADING_TEXTURES = 2;
  std::vector<std::unique_ptr<CFadingTexture>> m_fadingTextures; ///< fading out, oldest first

  // The old texture gives way to the fallback once the next one has been loading this long (ms).
  static constexpr unsigned int STALE_TEXTURE_DELAY = 1000;
  // Frame time at which the next texture was first seen loading.
  std::optional<unsigned int> m_nextLoadStart;

  std::string m_nameCurrent{};
  std::string m_nameNext{};
  std::string m_nameStaging{};

  std::string m_currentFallback;

  unsigned int m_crossFadeTime;
  unsigned int m_currentFadeTime;
  unsigned int m_lastRenderTime;

  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_imageFilterInfo;
  KODI::GUILIB::IMAGE_FILTER m_imageFilter{KODI::GUILIB::IMAGE_FILTER::UNKNOWN};

  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_diffuseFilterInfo;
  KODI::GUILIB::IMAGE_FILTER m_diffuseFilter{KODI::GUILIB::IMAGE_FILTER::UNKNOWN};
};
