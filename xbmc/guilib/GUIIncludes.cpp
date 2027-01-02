/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIIncludes.h"

#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "addons/Skin.h"
#include "filesystem/ResourceFile.h"
#include "guilib/GUIComponent.h"
#include "guilib/guiinfo/GUIInfoLabel.h"
#include "interfaces/info/SkinVariable.h"
#include "utils/Set.h"
#include "utils/StringUtils.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cstring>

namespace
{

constexpr auto CONSTANT_ATTRIBUTES = make_set<std::string_view>({
    "acceleration",
    "border",
    "center",
    "delay",
    "end",
    "h",
    "height",
    "max",
    "min",
    "repeat",
    "start",
    "time",
    "w",
    "width",
    "x",
    "y",

});

constexpr auto CONSTANT_NODES = make_set<std::string_view>({
    "bordersize",  "bottom",     "centerbottom",  "centerleft", "centerright", "centertop",
    "depth",       "fadetime",   "focusposition", "height",     "itemgap",     "left",
    "movement",    "offsetx",    "offsety",       "pauseatend", "posx",        "posy",
    "radioheight", "radioposx",  "radioposy",     "radiowidth", "right",       "sliderheight",
    "sliderwidth", "spinheight", "spinposx",      "spinposy",   "spinwidth",   "textoffsetx",
    "textoffsety", "textwidth",  "timeperimage",  "top",        "width",
});

constexpr std::string_view EXPRESSION_ATTRIBUTE = "condition";

constexpr auto EXPRESSION_NODES = make_set<std::string_view>({
    "enable",
    "selected",
    "usealttexture",
    "visible",
});

tinyxml2::XMLNode* InsertBeforeChild(tinyxml2::XMLNode* parent,
                                     tinyxml2::XMLNode* beforeThis,
                                     tinyxml2::XMLNode* addThis)
{
  tinyxml2::XMLNode* previous = beforeThis->PreviousSibling();
  return previous ? parent->InsertAfterChild(previous, addThis) : parent->InsertFirstChild(addThis);
}

// Keep direct placeholders preferred, then search child controls only. An
// unrelated nested include call owns its own <nested/> placeholders.
tinyxml2::XMLElement* FindNestedInControls(tinyxml2::XMLElement* node)
{
  if (auto* nested = node->FirstChildElement("nested"))
    return nested;

  if (std::string_view{node->Value()} != "control")
    return nullptr;

  for (auto* control = node->FirstChildElement("control"); control;
       control = control->NextSiblingElement("control"))
  {
    if (auto* nested = FindNestedInControls(control))
      return nested;
  }

  return nullptr;
}

tinyxml2::XMLElement* CopyTo(CXBMCTinyXML2& doc, const tinyxml2::XMLElement& element)
{
  return doc.InsertEndChild(element.DeepClone(&doc))->ToElement();
}

bool IsChildOfInclude(const tinyxml2::XMLNode& node)
{
  const tinyxml2::XMLElement* parent = node.Parent() ? node.Parent()->ToElement() : nullptr;
  return parent && strcmp(parent->Value(), "include") == 0;
}

} // namespace

using namespace KODI::GUILIB;

CGUIIncludes::CGUIIncludes() = default;

CGUIIncludes::~CGUIIncludes() = default;

void CGUIIncludes::Clear()
{
  m_includes.clear();
  m_defaults.clear();
  m_constants.clear();
  m_skinvariables.clear();
  m_files.clear();
  m_expressions.clear();
  m_skinMapManager.Clear();
  m_definitions.Clear();
}

void CGUIIncludes::Load(const std::string &file)
{
  if (!Load_Internal(file))
    return;
  FlattenExpressions();
  FlattenSkinVariableConditions();
}

bool CGUIIncludes::Load_Internal(const std::string &file)
{
  // check to see if we already have this loaded
  if (HasLoaded(file))
    return true;

  CXBMCTinyXML2 doc;
  if (!doc.LoadFile(file))
  {
    CLog::Log(LOGINFO, "Error loading include file {}: {} (line: {})", file, doc.ErrorStr(),
              doc.ErrorLineNum());
    return false;
  }

  const tinyxml2::XMLElement* root = doc.RootElement();
  if (!root || !StringUtils::EqualsNoCase(root->Value(), "includes"))
  {
    CLog::Log(LOGERROR, "Error loading include file {}: Root element <includes> required.", file);
    return false;
  }

  // load components
  LoadDefaults(root);
  LoadConstants(root);
  LoadExpressions(root);
  LoadVariables(root);
  LoadIncludes(root);
  LoadMaps(root);

  m_files.push_back(file);

  return true;
}

void CGUIIncludes::LoadDefaults(const tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  const tinyxml2::XMLElement* child = node->FirstChildElement("default");
  while (child)
  {
    const char *type = child->Attribute("type");
    if (type && child->FirstChild() && !m_defaults.contains(type))
      m_defaults.try_emplace(type, CopyTo(m_definitions, *child));

    child = child->NextSiblingElement("default");
  }
}

void CGUIIncludes::LoadExpressions(const tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  const tinyxml2::XMLElement* child = node->FirstChildElement("expression");
  while (child)
  {
    const char *tagName = child->Attribute("name");
    if (tagName && child->FirstChild())
      m_expressions.try_emplace(tagName, "[" + std::string{child->FirstChild()->Value()} + "]");

    child = child->NextSiblingElement("expression");
  }
}

void CGUIIncludes::LoadConstants(const tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  const tinyxml2::XMLElement* child = node->FirstChildElement("constant");
  while (child)
  {
    const char *tagName = child->Attribute("name");
    if (tagName && child->FirstChild())
      m_constants.try_emplace(tagName, child->FirstChild()->Value());

    child = child->NextSiblingElement("constant");
  }
}

void CGUIIncludes::LoadVariables(const tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  const tinyxml2::XMLElement* child = node->FirstChildElement("variable");
  while (child)
  {
    const char *tagName = child->Attribute("name");
    if (tagName && child->FirstChild() && !m_skinvariables.contains(tagName))
      m_skinvariables.try_emplace(tagName, CopyTo(m_definitions, *child));

    child = child->NextSiblingElement("variable");
  }
}

void CGUIIncludes::LoadMaps(const tinyxml2::XMLElement* node)
{
  m_skinMapManager.LoadMaps(node);
}

void CGUIIncludes::LoadIncludes(const tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  const tinyxml2::XMLElement* child = node->FirstChildElement("include");
  while (child)
  {
    const char *tagName = child->Attribute("name");
    if (tagName && child->FirstChild())
    {
      // we'll parse and store parameter list with defaults when include definition is first encountered
      // if there's a <definition> tag only use its body as the actually included part
      const tinyxml2::XMLElement* definitionTag = child->FirstChildElement("definition");
      const tinyxml2::XMLElement* includeBody = definitionTag ? definitionTag : child;

      // if there's a <param> tag there also must be a <definition> tag
      Params defaultParams;
      bool haveParamTags = GetParameters(child, "default", defaultParams);
      if (haveParamTags && !definitionTag)
        CLog::Log(LOGWARNING, "Skin has invalid include definition: {}", tagName);
      else if (!m_includes.contains(tagName))
        m_includes.try_emplace(tagName, CopyTo(m_definitions, *includeBody),
                               std::move(defaultParams));
    }
    else if (child->Attribute("file"))
    {
      auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      std::string file = skin ? skin->GetSkinPath(child->Attribute("file")) : "";
      const char *condition = child->Attribute("condition");

      if (condition)
      { // load include file if condition evals to true
        if (CServiceBroker::GetGUI()->GetInfoManager().Register(condition)->Get(
                INFO::DEFAULT_CONTEXT))
          Load_Internal(file);
      }
      else
        Load_Internal(file);
    }
    child = child->NextSiblingElement("include");
  }
}

void CGUIIncludes::FlattenExpressions()
{
  std::vector<std::string> resolved(1);
  for (auto& [key, value] : m_expressions)
  {
    resolved[0] = key;
    FlattenExpression(value, resolved);
  }
}

void CGUIIncludes::FlattenExpression(std::string &expression, const std::vector<std::string> &resolved)
{
  std::string original(expression);
  GUIINFO::CGUIInfoLabel::ReplaceSpecialKeywordReferences(
      expression, "EXP",
      [&](const std::string& expressionName) -> std::string
      {
        if (std::ranges::find(resolved, expressionName) != resolved.end())
        {
          CLog::Log(LOGERROR, "Skin has a circular expression \"{}\": {}", resolved.back(),
                    original);
          return std::string();
        }
        auto it = m_expressions.find(expressionName);
        if (it == m_expressions.end())
          return std::string();

        std::vector<std::string> rescopy = resolved;
        rescopy.push_back(expressionName);
        FlattenExpression(it->second, rescopy);

        return it->second;
      });
}

void CGUIIncludes::FlattenSkinVariableConditions()
{
  for (auto& variable : m_skinvariables)
  {
    tinyxml2::XMLElement* valueNode = variable.second->FirstChildElement("value");
    while (valueNode)
    {
      const char *condition = valueNode->Attribute("condition");
      if (condition)
        valueNode->SetAttribute("condition", ResolveExpressions(condition).c_str());

      valueNode = valueNode->NextSiblingElement("value");
    }
  }
}

bool CGUIIncludes::HasLoaded(const std::string &file) const
{
  for (const auto& loadedFile : m_files)
  {
    if (loadedFile == file)
      return true;
  }
  return false;
}

void CGUIIncludes::Resolve(tinyxml2::XMLElement* node,
                           std::map<INFO::InfoPtr, bool>* xmlIncludeConditions /* = nullptr */)
{
  if (!node)
    return;

  SetDefaults(node);
  ResolveConstants(node);
  ResolveExpressions(node);
  ResolveIncludes(node, xmlIncludeConditions);

  tinyxml2::XMLElement* child = node->FirstChildElement();
  while (child)
  {
    // recursive call
    Resolve(child, xmlIncludeConditions);
    child = child->NextSiblingElement();
  }
}

void CGUIIncludes::SetDefaults(tinyxml2::XMLElement* node)
{
  if (std::string_view{node->Value()} != "control")
    return;

  std::string type = XMLUtils::GetAttribute(node, "type");
  const auto it = m_defaults.find(type);
  if (it != m_defaults.end())
  {
    // we don't insert <left> et. al. if <posx> or <posy> is specified
    bool hasPosX(node->FirstChildElement("posx") != nullptr);
    bool hasPosY(node->FirstChildElement("posy") != nullptr);

    const tinyxml2::XMLElement* element = (*it).second;
    const tinyxml2::XMLElement* tag = element->FirstChildElement();
    while (tag)
    {
      std::string_view value = tag->Value();
      bool skip(false);
      if (hasPosX && (value == "left" || value == "right" || value == "centerleft" || value == "centerright"))
        skip = true;
      if (hasPosY && (value == "top" || value == "bottom" || value == "centertop" || value == "centerbottom"))
        skip = true;
      // we insert at the end of block
      if (!skip)
        node->InsertEndChild(tag->DeepClone(node->GetDocument()));
      tag = tag->NextSiblingElement();
    }
  }
}

void CGUIIncludes::ResolveConstants(tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  tinyxml2::XMLNode* child = node->FirstChild();
  if (child && child->ToText() && CONSTANT_NODES.contains(node->Value()))
  {
    child->SetValue(ResolveConstant(child->Value()).c_str());
  }
  else
  {
    const tinyxml2::XMLAttribute* attribute = node->FirstAttribute();
    while (attribute)
    {
      if (CONSTANT_ATTRIBUTES.contains(attribute->Name()))
        node->SetAttribute(attribute->Name(), ResolveConstant(attribute->Value()).c_str());

      attribute = attribute->Next();
    }
  }
}

void CGUIIncludes::ResolveExpressions(tinyxml2::XMLElement* node)
{
  if (!node)
    return;

  tinyxml2::XMLNode* child = node->FirstChild();
  if (child && child->ToText() && EXPRESSION_NODES.contains(node->Value()))
  {
    child->SetValue(ResolveExpressions(child->Value()).c_str());
  }
  else
  {
    const tinyxml2::XMLAttribute* attribute = node->FirstAttribute();
    while (attribute)
    {
      if (EXPRESSION_ATTRIBUTE == attribute->Name())
        node->SetAttribute(attribute->Name(), ResolveExpressions(attribute->Value()).c_str());

      attribute = attribute->Next();
    }
  }
}

void CGUIIncludes::ResolveIncludes(
    tinyxml2::XMLElement* node, std::map<INFO::InfoPtr, bool>* xmlIncludeConditions /* = nullptr */)
{
  if (!node)
    return;

  tinyxml2::XMLElement* include = node->FirstChildElement("include");
  while (include)
  {
    // file: load includes from specified XML file
    const char *file = include->Attribute("file");
    if (file)
    {
      const CURL includeUrl{file};

      if (includeUrl.IsProtocol("resource"))
      {
        std::string resourceFile;

        if (!XFILE::CResourceFile::TranslatePath(includeUrl, resourceFile))
        {
          CLog::Log(LOGERROR, "Unable to translate resource include file: {}", file);
          include = include->NextSiblingElement("include");
          continue;
        }

        CLog::Log(LOGDEBUG, "Includes: resolved resource include '{}' to '{}'", file, resourceFile);
        Load(resourceFile);
      }
      else
      {
        auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
        if (skin)
          Load(skin->GetSkinPath(file));
      }
    }

    // condition: process include if condition evals to true
    const char *condition = include->Attribute("condition");
    if (condition)
    {
      INFO::InfoPtr conditionID =
          CServiceBroker::GetGUI()->GetInfoManager().Register(ResolveExpressions(condition));
      bool value = false;

      if (conditionID)
      {
        value = conditionID->Get(INFO::DEFAULT_CONTEXT);

        if (xmlIncludeConditions)
          xmlIncludeConditions->insert(std::make_pair(conditionID, value));
      }

      if (!value)
      {
        include = include->NextSiblingElement("include");
        continue;
      }
    }

    Params params;
    std::string tagName;

    // determine which form of include call we have
    const char *name = include->Attribute("content");
    if (name)
    {
      // <include content="MyControl" />
      // or
      // <include content="MyControl">
      //   <param name="posx" value="225" />
      //   <param name="posy">150</param>
      //   ...
      // </include>
      tagName = name;
      GetParameters(include, "value", params);
    }
    else
    {
      const tinyxml2::XMLNode* child = include->FirstChild();
      if (child && child->ToText())
      {
        // <include>MyControl</include>
        // old-style includes for backward compatibility
        tagName = child->Value();
      }
    }

    // check, whether the include exists and therefore should be replaced by its definition
    auto it = m_includes.find(tagName);
    if (it != m_includes.end())
    {
      const tinyxml2::XMLElement* includeDefinition = it->second.first;

      // combine passed include parameters with their default values into a single list (no overwrites)
      const Params& defaultParams = it->second.second;
      params.insert(defaultParams.begin(), defaultParams.end());

      // process include definition
      const tinyxml2::XMLElement* includeDefinitionChild = includeDefinition->FirstChildElement();
      while (includeDefinitionChild)
      {
        // insert before <include> element to keep order of occurrence in xml file
        tinyxml2::XMLElement* insertedNode =
            InsertBeforeChild(node, include, includeDefinitionChild->DeepClone(node->GetDocument()))
                ->ToElement();

        // process nested
        InsertNested(node, include, insertedNode);

        // resolve parameters even if parameter list is empty (to remove param references)
        ResolveParametersForNode(insertedNode, params);

        includeDefinitionChild = includeDefinitionChild->NextSiblingElement();
      }

      // remove the include element itself
      node->DeleteChild(include);

      include = node->FirstChildElement("include");
    }
    else
    { // invalid include
      CLog::Log(LOGWARNING, "Skin has invalid include: {}", tagName);
      include = include->NextSiblingElement("include");
    }
  }
}

void CGUIIncludes::InsertNested(tinyxml2::XMLElement* controls,
                                tinyxml2::XMLElement* include,
                                tinyxml2::XMLElement* node)
{
  tinyxml2::XMLElement* target;
  tinyxml2::XMLElement* nested;

  if (std::string_view{node->Value()} == "nested")
  {
    nested = node;
    target = controls;
  }
  else
  {
    nested = FindNestedInControls(node);
    target = nested ? nested->Parent()->ToElement() : node;
  }

  if (nested)
  {
    // copy all child elements except param elements
    const tinyxml2::XMLElement* child = include->FirstChildElement();
    while (child)
    {
      if (std::string_view{child->Value()} != "param")
      {
        // insert before <nested> element to keep order of occurrence in xml file
        InsertBeforeChild(target, nested, child->DeepClone(target->GetDocument()));
      }
      child = child->NextSiblingElement();
    }
    if (nested != node)
      target->DeleteChild(nested);
  }

}

bool CGUIIncludes::GetParameters(const tinyxml2::XMLElement* include,
                                 const char* valueAttribute,
                                 Params& params)
{
  bool foundAny = false;

  // collect parameters from include tag
  // <include content="MyControl">
  //   <param name="posx" value="225" /> <!-- comments and other tags are ignored here -->
  //   <param name="posy">150</param>
  //   ...
  // </include>

  if (include)
  {
    const tinyxml2::XMLElement* param = include->FirstChildElement("param");
    foundAny = param != NULL;  // doesn't matter if param isn't entirely valid
    while (param)
    {
      std::string paramName = XMLUtils::GetAttribute(param, "name");
      if (!paramName.empty())
      {
        std::string paramValue;

        // <param name="posx" value="120" />
        const char *value = param->Attribute(valueAttribute);         // try attribute first
        if (value)
          paramValue = value;
        else
        {
          // <param name="posx">120</param>
          const tinyxml2::XMLNode* child = param->FirstChild();
          if (child && child->ToText())
            paramValue = child->Value(); // and then tag value
        }

        params.insert({ paramName, paramValue });                     // no overwrites
      }
      param = param->NextSiblingElement("param");
    }
  }

  return foundAny;
}

void CGUIIncludes::ResolveParametersForNode(tinyxml2::XMLElement* node, const Params& params)
{
  if (!node)
    return;
  std::string newValue;
  // run through this element's attributes, resolving any parameters
  const tinyxml2::XMLAttribute* attribute = node->FirstAttribute();
  while (attribute)
  {
    ResolveParamsResult result = ResolveParameters(attribute->Value(), newValue, params);
    if (result == SINGLE_UNDEFINED_PARAM_RESOLVED && strcmp(node->Value(), "param") == 0 &&
        strcmp(attribute->Name(), "value") == 0 && IsChildOfInclude(*node))
    {
      // special case: passing <param name="someName" value="$PARAM[undefinedParam]" /> to the nested include
      // this usually happens when trying to forward a missing parameter from the enclosing include to the nested include
      // problem: since 'undefinedParam' is not defined, it expands to <param name="someName" value="" /> and overrides any default value set with <param name="someName" default="someValue" /> in the nested include
      // to prevent this, we'll completely remove this parameter from the nested include call so that the default value can be correctly picked up later
      node->Parent()->DeleteChild(node);
      return;
    }
    else if (result != NO_PARAMS_FOUND)
      node->SetAttribute(attribute->Name(), newValue.c_str());
    attribute = attribute->Next();
  }
  // run through this element's value and children, resolving any parameters
  tinyxml2::XMLNode* child = node->FirstChild();
  if (child)
  {
    if (child->ToText())
    {
      ResolveParamsResult result = ResolveParameters(child->Value(), newValue, params);
      if (result == SINGLE_UNDEFINED_PARAM_RESOLVED && strcmp(node->Value(), "param") == 0 &&
          IsChildOfInclude(*node))
      {
        // special case: passing <param name="someName">$PARAM[undefinedParam]</param> to the nested include
        // we'll remove the offending param tag same as above
        node->Parent()->DeleteChild(node);
      }
      else if (result != NO_PARAMS_FOUND)
        child->SetValue(newValue.c_str());
    }
    else if (child->ToElement() || child->ToComment())
    {
      do
      {
        // save next as current child might be removed from the tree
        tinyxml2::XMLElement* next = child->NextSiblingElement();

        if (child->ToElement())
          ResolveParametersForNode(child->ToElement(), params);

        child = next;
      }
      while (child);
    }
  }
}

class ParamReplacer
{
  const std::map<std::string, std::string>& m_params;
  // keep some stats so that we know exactly what's been resolved
  int m_numTotalParams = 0;
  int m_numUndefinedParams = 0;

public:
  explicit ParamReplacer(const std::map<std::string, std::string>& params) : m_params(params) {}
  int GetNumTotalParams() const { return m_numTotalParams; }
  int GetNumDefinedParams() const { return m_numTotalParams - m_numUndefinedParams; }
  int GetNumUndefinedParams() const { return m_numUndefinedParams; }

  std::string operator()(const std::string &paramName)
  {
    m_numTotalParams++;
    std::map<std::string, std::string>::const_iterator it = m_params.find(paramName);
    if (it != m_params.end())
      return it->second;
    m_numUndefinedParams++;
    return "";
  }
};

CGUIIncludes::ResolveParamsResult CGUIIncludes::ResolveParameters(const std::string& strInput, std::string& strOutput, const Params& params)
{
  ParamReplacer paramReplacer(params);
  if (GUIINFO::CGUIInfoLabel::ReplaceSpecialKeywordReferences(strInput, "PARAM", std::ref(paramReplacer), strOutput))
    // detect special input values of the form "$PARAM[undefinedParam]" (with no extra characters around)
    return paramReplacer.GetNumUndefinedParams() == 1 && paramReplacer.GetNumTotalParams() == 1 && strOutput.empty() ? SINGLE_UNDEFINED_PARAM_RESOLVED : PARAMS_RESOLVED;
  return NO_PARAMS_FOUND;
}

std::string CGUIIncludes::ResolveConstant(const std::string &constant) const
{
  std::vector<std::string> values = StringUtils::Split(constant, ",");
  for (auto& i : values)
  {
    const auto it = m_constants.find(i);
    if (it != m_constants.end())
      i = it->second;
  }
  return StringUtils::Join(values, ",");
}

std::string CGUIIncludes::ResolveExpressions(const std::string &expression) const
{
  std::string work(expression);
  GUIINFO::CGUIInfoLabel::ReplaceSpecialKeywordReferences(
      work, "EXP",
      [this](const std::string& str) -> std::string
      {
        const auto it = m_expressions.find(str);
        if (it != m_expressions.end())
          return it->second;
        return "";
      });

  return work;
}

const INFO::CSkinVariableString* CGUIIncludes::CreateSkinVariable(const std::string& name, int context)
{
  const auto it = m_skinvariables.find(name);
  if (it != m_skinvariables.end())
    return INFO::CSkinVariable::CreateFromXML(*it->second, context);
  return NULL;
}

std::string CGUIIncludes::LookupSkinMap(std::string_view mapName, std::string_view key) const
{
  return m_skinMapManager.Lookup(mapName, key);
}
