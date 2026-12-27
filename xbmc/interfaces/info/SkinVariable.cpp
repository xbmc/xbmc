/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SkinVariable.h"

#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"

#include <tinyxml2.h>

using namespace INFO;
using namespace KODI;

const CSkinVariableString* CSkinVariable::CreateFromXML(const tinyxml2::XMLElement& node,
                                                        int context)
{
  const char* name = node.Attribute("name");
  if (name)
  {
    CSkinVariableString* tmp = new CSkinVariableString;
    tmp->m_name = name;
    tmp->m_context = context;
    const tinyxml2::XMLElement* valuenode = node.FirstChildElement("value");
    while (valuenode)
    {
      CSkinVariableString::ConditionLabelPair pair;
      const char *condition = valuenode->Attribute("condition");
      if (condition)
        pair.m_condition = CServiceBroker::GetGUI()->GetInfoManager().Register(condition, context);

      std::string label = valuenode->FirstChild() ? valuenode->FirstChild()->Value() : "";
      pair.m_label = GUILIB::GUIINFO::CGUIInfoLabel(label);
      tmp->m_conditionLabelPairs.push_back(pair);
      if (!pair.m_condition)
        break; // once we reach default value (without condition) break iterating

      valuenode = valuenode->NextSiblingElement("value");
    }
    if (!tmp->m_conditionLabelPairs.empty())
      return tmp;
    delete tmp;
  }
  return NULL;
}

CSkinVariableString::CSkinVariableString() = default;

int CSkinVariableString::GetContext() const
{
  return m_context;
}

const std::string& CSkinVariableString::GetName() const
{
  return m_name;
}

std::string CSkinVariableString::GetValue(int contextWindow,
                                          bool preferImage /* = false */,
                                          const CGUIListItem* item /* = nullptr */) const
{
  for (const auto& it : m_conditionLabelPairs)
  {
    // use propagated context in case this skin variable has the default context (i.e. if not tied to a specific window)
    // nested skin variables are supported
    int context = m_context == INFO::DEFAULT_CONTEXT ? contextWindow : m_context;
    if (!it.m_condition || it.m_condition->Get(context, item))
    {
      // Evaluated on a copy: a label writes its caches while it is read, and
      // this variable may be read by several threads at once.
      const KODI::GUILIB::GUIINFO::CGUIInfoLabel label{it.m_label};
      return item ? label.GetItemLabel(item, preferImage) : label.GetLabel(context, preferImage);
    }
  }
  return "";
}
