/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonUtils.h"

#include "LanguageHook.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/Application.h"
#include "guilib/GUIComponent.h"
#include "utils/XBMCTinyXML2.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#ifdef ENABLE_XBMC_TRACE_API
#include "utils/log.h"
#endif

namespace XBMCAddonUtils
{
  GuiLock::GuiLock(XBMCAddon::LanguageHook* languageHook, bool offScreen)
    : m_languageHook(languageHook), m_offScreen(offScreen)
  {
    if (!m_languageHook)
      m_languageHook = XBMCAddon::LanguageHook::GetLanguageHook();
    if (m_languageHook)
      m_languageHook->DelayedCallOpen();

    if (!m_offScreen)
      g_application.LockFrameMoveGuard();
  }

  GuiLock::~GuiLock()
  {
    if (!m_offScreen)
      g_application.UnlockFrameMoveGuard();

    if (m_languageHook)
      m_languageHook->DelayedCallClose();
  }

  PlayingItemLock::PlayingItemLock(XBMCAddon::LanguageHook* languageHook, bool offScreen)
    : m_languageHook(languageHook),
      m_offScreen(offScreen)
  {
    if (m_offScreen)
      return;

    CGraphicContext& gfxContext = CServiceBroker::GetWinSystem()->GetGfxContext();
    if (gfxContext.try_lock())
      return;

    if (m_languageHook)
    {
      m_languageHook->DelayedCallOpen();
      m_gilReleased = true;
    }
    gfxContext.lock();
  }

  PlayingItemLock::~PlayingItemLock()
  {
    if (m_offScreen)
      return;

    CServiceBroker::GetWinSystem()->GetGfxContext().unlock();
    if (m_gilReleased)
      m_languageHook->DelayedCallClose();
  }

  static char defaultImage[1024];

  const char *getDefaultImage(const char* cControlType, const char* cTextureType)
  {
    // create an xml block so that we can resolve our defaults
    // <control type="type">
    //   <description />
    // </control>
    CXBMCTinyXML2 doc;
    tinyxml2::XMLElement* control = doc.NewElement("control");
    doc.InsertEndChild(control);
    control->SetAttribute("type", cControlType);
    control->InsertEndChild(doc.NewElement("description"));
    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    if (skin)
      skin->ResolveIncludes(control);

    // ok, now check for our texture type
    const tinyxml2::XMLElement* pTexture = control->FirstChildElement(cTextureType);
    if (pTexture)
    {
      // found our textureType
      const tinyxml2::XMLNode* pNode = pTexture->FirstChild();
      if (pNode && pNode->Value()[0] != '-')
      {
        strncpy(defaultImage, pNode->Value(), sizeof(defaultImage));
        defaultImage[sizeof(defaultImage) - 1] = '\0';
        return defaultImage;
      }
    }
    return "";
  }

#ifdef ENABLE_XBMC_TRACE_API
  static thread_local TraceGuard* tlParent;

  static char** getSpacesArray(int size)
  {
    char** ret = new char*[size];
    for (int i = 0; i < size; i++)
    {
      ret[i] = new char[i + 1];

      int j;
      for (j = 0; j < i; j++)
        ret[i][j] = ' ';
      ret[i][j] = 0;
    }
    return ret;
  }

  static char** spaces = getSpacesArray(256);

  const char* TraceGuard::getSpaces() { return spaces[depth]; }

  TraceGuard::TraceGuard(const char* _function) :function(_function)
  {
    parent = tlParent;
    depth = parent == NULL ? 0 : parent->depth + 1;

    tlParent = this;

    CLog::Log(LOGDEBUG, "{}NEWADDON Entering {}", spaces[depth], function);
  }

  TraceGuard::TraceGuard() :function(NULL)
  {
    parent = tlParent;
    depth = parent == NULL ? 0 : parent->depth + 1;
    tlParent = this;
    // silent
  }

  TraceGuard::~TraceGuard()
  {
    if (function)
      CLog::Log(LOGDEBUG, "{}NEWADDON Leaving {}", spaces[depth], function);

    // need to pop the stack
    tlParent = this->parent;
  }
#endif


}
