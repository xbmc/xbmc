/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIControlFactory.h"

#include "GUIAction.h"
#include "GUIBorderedImage.h"
#include "GUIButtonControl.h"
#include "GUIColorButtonControl.h"
#include "GUIColorManager.h"
#include "GUIControlGroup.h"
#include "GUIControlGroupList.h"
#include "GUIEditControl.h"
#include "GUIFadeLabelControl.h"
#include "GUIFixedListContainer.h"
#include "GUIFontManager.h"
#include "GUIImage.h"
#include "GUIInfoManager.h"
#include "GUILabelControl.h"
#include "GUIListContainer.h"
#include "GUIListGroup.h"
#include "GUIListLabel.h"
#include "GUIMoverControl.h"
#include "GUIMultiImage.h"
#include "GUIPanelContainer.h"
#include "GUIProgressControl.h"
#include "GUIRSSControl.h"
#include "GUIRadioButtonControl.h"
#include "GUIRangesControl.h"
#include "GUIRenderingControl.h"
#include "GUIResizeControl.h"
#include "GUIScrollBarControl.h"
#include "GUISettingsSliderControl.h"
#include "GUISliderControl.h"
#include "GUISpinControl.h"
#include "GUISpinControlEx.h"
#include "GUITextBox.h"
#include "GUIToggleButtonControl.h"
#include "GUIUtils.h"
#include "GUIVideoControl.h"
#include "GUIVisualisationControl.h"
#include "GUIWrappingListContainer.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "cores/RetroPlayer/guicontrols/GUIGameControl.h"
#include "games/controllers/guicontrols/GUIGameController.h"
#include "games/controllers/guicontrols/GUIGameControllerList.h"
#include "guilib/GUIControlGroupMask.h"
#include "input/actions/ActionIDs.h"
#include "pvr/guilib/GUIEPGGridContainer.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/CharsetConverter.h"
#include "utils/RssManager.h"
#include "utils/StringUtils.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"

#include <array>

#include <tinyxml2.h>

using namespace KODI;
using namespace KODI::GUILIB;
using namespace PVR;

typedef struct
{
  const char* name;
  CGUIControl::GUICONTROLTYPES type;
} ControlMapping;

static const ControlMapping controls[] = {
    {"button", CGUIControl::GUICONTROL_BUTTON},
    {"colorbutton", CGUIControl::GUICONTROL_COLORBUTTON},
    {"edit", CGUIControl::GUICONTROL_EDIT},
    {"epggrid", CGUIControl::GUICONTAINER_EPGGRID},
    {"fadelabel", CGUIControl::GUICONTROL_FADELABEL},
    {"fixedlist", CGUIControl::GUICONTAINER_FIXEDLIST},
    {"gamecontroller", CGUIControl::GUICONTROL_GAMECONTROLLER},
    {"gamecontrollerlist", CGUIControl::GUICONTROL_GAMECONTROLLERLIST},
    {"gamewindow", CGUIControl::GUICONTROL_GAME},
    {"group", CGUIControl::GUICONTROL_GROUP},
    {"group", CGUIControl::GUICONTROL_LISTGROUP},
    {"grouplist", CGUIControl::GUICONTROL_GROUPLIST},
    {"groupmask", CGUIControl::GUICONTROL_GROUPMASK},
    {"image", CGUIControl::GUICONTROL_IMAGE},
    {"image", CGUIControl::GUICONTROL_BORDEREDIMAGE},
    {"label", CGUIControl::GUICONTROL_LABEL},
    {"label", CGUIControl::GUICONTROL_LISTLABEL},
    {"list", CGUIControl::GUICONTAINER_LIST},
    {"mover", CGUIControl::GUICONTROL_MOVER},
    {"multiimage", CGUIControl::GUICONTROL_MULTI_IMAGE},
    {"panel", CGUIControl::GUICONTAINER_PANEL},
    {"progress", CGUIControl::GUICONTROL_PROGRESS},
    {"radiobutton", CGUIControl::GUICONTROL_RADIO},
    {"ranges", CGUIControl::GUICONTROL_RANGES},
    {"renderaddon", CGUIControl::GUICONTROL_RENDERADDON},
    {"resize", CGUIControl::GUICONTROL_RESIZE},
    {"rss", CGUIControl::GUICONTROL_RSS},
    {"scrollbar", CGUIControl::GUICONTROL_SCROLLBAR},
    {"slider", CGUIControl::GUICONTROL_SLIDER},
    {"sliderex", CGUIControl::GUICONTROL_SETTINGS_SLIDER},
    {"spincontrol", CGUIControl::GUICONTROL_SPIN},
    {"spincontrolex", CGUIControl::GUICONTROL_SPINEX},
    {"textbox", CGUIControl::GUICONTROL_TEXTBOX},
    {"togglebutton", CGUIControl::GUICONTROL_TOGGLEBUTTON},
    {"videowindow", CGUIControl::GUICONTROL_VIDEO},
    {"visualisation", CGUIControl::GUICONTROL_VISUALISATION},
    {"wraplist", CGUIControl::GUICONTAINER_WRAPLIST},
};

namespace
{
/*!
 * \brief Retrieve vertical alignment tag value
 * \param[in] rootNode root XML node
 * \param[in] tag tag name
 * \param[out] alignment vertical alignment - one of the values provided in values
 * \param[in] values values for unknown, top, center and bottom vertical alignment (in that order)
 * \return true when the tag is found, false otherwise
 */
template<typename T>
bool GetAlignmentY(const tinyxml2::XMLNode* rootNode,
                   const char* tag,
                   T& alignment,
                   std::array<T, 4> values)
{
  const tinyxml2::XMLElement* pNode = rootNode->FirstChildElement(tag);
  if (!pNode || !pNode->FirstChild())
    return false;

  const std::string strAlign = pNode->FirstChild()->Value();

  alignment = values[0];
  if (strAlign == "top")
    alignment = values[1];
  else if (strAlign == "center")
    alignment = values[2];
  else if (strAlign == "bottom")
    alignment = values[3];

  return true;
}
} // namespace

CGUIControl::GUICONTROLTYPES CGUIControlFactory::TranslateControlType(const std::string& type)
{
  for (const ControlMapping& control : controls)
    if (StringUtils::EqualsNoCase(type, control.name))
      return control.type;
  return CGUIControl::GUICONTROL_UNKNOWN;
}

std::string CGUIControlFactory::TranslateControlType(CGUIControl::GUICONTROLTYPES type)
{
  for (const ControlMapping& control : controls)
    if (type == control.type)
      return control.name;
  return "";
}

CGUIControlFactory::CGUIControlFactory(void) = default;

CGUIControlFactory::~CGUIControlFactory(void) = default;

bool CGUIControlFactory::GetIntRange(const tinyxml2::XMLNode* pRootNode,
                                     const char* strTag,
                                     int& iMinValue,
                                     int& iMaxValue,
                                     int& iIntervalValue)
{
  const tinyxml2::XMLElement* pNode = pRootNode->FirstChildElement(strTag);
  if (!pNode || !pNode->FirstChild())
    return false;
  iMinValue = atoi(pNode->FirstChild()->Value());
  const char* maxValue = strchr(pNode->FirstChild()->Value(), ',');
  if (maxValue)
  {
    maxValue++;
    iMaxValue = atoi(maxValue);

    const char* intervalValue = strchr(maxValue, ',');
    if (intervalValue)
    {
      intervalValue++;
      iIntervalValue = atoi(intervalValue);
    }
  }

  return true;
}

bool CGUIControlFactory::GetFloatRange(const tinyxml2::XMLNode* pRootNode,
                                       const char* strTag,
                                       float& fMinValue,
                                       float& fMaxValue,
                                       float& fIntervalValue)
{
  const tinyxml2::XMLElement* pNode = pRootNode->FirstChildElement(strTag);
  if (!pNode || !pNode->FirstChild())
    return false;
  fMinValue = (float)atof(pNode->FirstChild()->Value());
  const char* maxValue = strchr(pNode->FirstChild()->Value(), ',');
  if (maxValue)
  {
    maxValue++;
    fMaxValue = (float)atof(maxValue);

    const char* intervalValue = strchr(maxValue, ',');
    if (intervalValue)
    {
      intervalValue++;
      fIntervalValue = (float)atof(intervalValue);
    }
  }

  return true;
}

float CGUIControlFactory::ParsePosition(const char* pos, const float parentSize)
{
  char* end = NULL;
  float value = pos ? (float)strtod(pos, &end) : 0;
  if (end)
  {
    if (*end == 'r')
      value = parentSize - value;
    else if (*end == '%')
      value = value * parentSize / 100.0f;
  }
  return value;
}

bool CGUIControlFactory::GetPosition(const tinyxml2::XMLNode* node,
                                     const char* strTag,
                                     const float parentSize,
                                     float& value)
{
  const tinyxml2::XMLElement* pNode = node->FirstChildElement(strTag);
  if (!pNode || !pNode->FirstChild())
    return false;

  value = ParsePosition(pNode->FirstChild()->Value(), parentSize);
  return true;
}

bool CGUIControlFactory::GetDimension(const tinyxml2::XMLNode* pRootNode,
                                      const char* strTag,
                                      const float parentSize,
                                      float& value,
                                      float& min)
{
  const tinyxml2::XMLElement* pNode = pRootNode->FirstChildElement(strTag);
  if (!pNode || !pNode->FirstChild())
    return false;
  if (0 == StringUtils::CompareNoCase("auto", pNode->FirstChild()->Value(), 4))
  { // auto-width - at least min must be set
    value = ParsePosition(pNode->Attribute("max"), parentSize);
    min = ParsePosition(pNode->Attribute("min"), parentSize);
    if (!min)
      min = 1;
    return true;
  }
  value = ParsePosition(pNode->FirstChild()->Value(), parentSize);
  return true;
}

bool CGUIControlFactory::GetDimensions(const tinyxml2::XMLNode* node,
                                       const char* leftTag,
                                       const char* rightTag,
                                       const char* centerLeftTag,
                                       const char* centerRightTag,
                                       const char* widthTag,
                                       const float parentSize,
                                       float& left,
                                       float& width,
                                       float& min_width)
{
  float center = 0, right = 0;

  // read from the XML
  bool hasLeft = GetPosition(node, leftTag, parentSize, left);
  bool hasCenter = GetPosition(node, centerLeftTag, parentSize, center);
  if (!hasCenter && GetPosition(node, centerRightTag, parentSize, center))
  {
    center = parentSize - center;
    hasCenter = true;
  }
  bool hasRight = false;
  if (GetPosition(node, rightTag, parentSize, right))
  {
    right = parentSize - right;
    hasRight = true;
  }
  bool hasWidth = GetDimension(node, widthTag, parentSize, width, min_width);

  if (!hasLeft)
  { // figure out position
    if (hasCenter) // no left specified
    {
      if (hasWidth)
      {
        left = center - width / 2;
        hasLeft = true;
      }
      else
      {
        if (hasRight)
        {
          width = (right - center) * 2;
          left = right - width;
          hasLeft = true;
        }
      }
    }
    else if (hasRight) // no left or centre
    {
      if (hasWidth)
      {
        left = right - width;
        hasLeft = true;
      }
    }
  }
  if (!hasWidth)
  {
    if (hasRight)
    {
      width = std::max(0.0f, right - left); // if left=0, this fills to size of parent
      hasLeft = true;
      hasWidth = true;
    }
    else if (hasCenter)
    {
      if (hasLeft)
      {
        width = std::max(0.0f, (center - left) * 2);
        hasWidth = true;
      }
      else if (center > 0 && center < parentSize)
      { // centre given, so fill to edge of parent
        width = std::max(0.0f, std::min(parentSize - center, center) * 2);
        left = center - width / 2;
        hasLeft = true;
        hasWidth = true;
      }
    }
    else if (hasLeft) // neither right nor center specified
    {
      width = std::max(0.0f, parentSize - left); // if left=0, this fills to parent
      hasWidth = true;
    }
  }
  return hasLeft && hasWidth;
}

bool CGUIControlFactory::GetAspectRatio(const tinyxml2::XMLNode* pRootNode,
                                        const char* strTag,
                                        CAspectRatio& aspect)
{
  std::string ratio;
  const tinyxml2::XMLElement* node = pRootNode->FirstChildElement(strTag);
  if (!node || !node->FirstChild())
    return false;

  ratio = node->FirstChild()->Value();
  if (StringUtils::EqualsNoCase(ratio, "keep"))
    aspect.ratio = CAspectRatio::KEEP;
  else if (StringUtils::EqualsNoCase(ratio, "scale"))
    aspect.ratio = CAspectRatio::SCALE;
  else if (StringUtils::EqualsNoCase(ratio, "center"))
    aspect.ratio = CAspectRatio::CENTER;
  else if (StringUtils::EqualsNoCase(ratio, "stretch"))
    aspect.ratio = CAspectRatio::STRETCH;

  const char* attribute = node->Attribute("align");
  if (attribute)
  {
    std::string align(attribute);
    if (StringUtils::EqualsNoCase(align, "center"))
      aspect.align = ASPECT_ALIGN_CENTER | (aspect.align & ASPECT_ALIGNY_MASK);
    else if (StringUtils::EqualsNoCase(align, "right"))
      aspect.align = ASPECT_ALIGN_RIGHT | (aspect.align & ASPECT_ALIGNY_MASK);
    else if (StringUtils::EqualsNoCase(align, "left"))
      aspect.align = ASPECT_ALIGN_LEFT | (aspect.align & ASPECT_ALIGNY_MASK);
  }
  attribute = node->Attribute("aligny");
  if (attribute)
  {
    std::string align(attribute);
    if (StringUtils::EqualsNoCase(align, "center"))
      aspect.align = ASPECT_ALIGNY_CENTER | (aspect.align & ASPECT_ALIGN_MASK);
    else if (StringUtils::EqualsNoCase(align, "bottom"))
      aspect.align = ASPECT_ALIGNY_BOTTOM | (aspect.align & ASPECT_ALIGN_MASK);
    else if (StringUtils::EqualsNoCase(align, "top"))
      aspect.align = ASPECT_ALIGNY_TOP | (aspect.align & ASPECT_ALIGN_MASK);
  }
  attribute = node->Attribute("scalediffuse");
  if (attribute)
  {
    std::string scale(attribute);
    if (StringUtils::EqualsNoCase(scale, "true") || StringUtils::EqualsNoCase(scale, "yes"))
      aspect.scaleDiffuse = true;
    else
      aspect.scaleDiffuse = false;
  }
  return true;
}

bool CGUIControlFactory::GetInfoTexture(const tinyxml2::XMLNode* pRootNode,
                                        const char* strTag,
                                        CTextureInfo& image,
                                        GUIINFO::CGUIInfoLabel& info,
                                        int parentID)
{
  GetTexture(pRootNode, strTag, image);
  image.filename = "";
  GetInfoLabel(pRootNode, strTag, info, parentID);
  return true;
}

bool CGUIControlFactory::GetTexture(const tinyxml2::XMLNode* pRootNode,
                                    const char* strTag,
                                    CTextureInfo& image)
{
  const tinyxml2::XMLElement* pNode = pRootNode->FirstChildElement(strTag);
  if (!pNode)
    return false;
  const char* border = pNode->Attribute("border");
  if (border)
  {
    GetRectFromString(border, image.border);
    const char* borderinfill = pNode->Attribute("infill");
    image.m_infill = (!borderinfill || !StringUtils::EqualsNoCase(borderinfill, "false"));
  }
  image.orientation = 0;
  const char* flipX = pNode->Attribute("flipx");
  if (flipX && StringUtils::CompareNoCase(flipX, "true") == 0)
    image.orientation = 1;
  const char* flipY = pNode->Attribute("flipy");
  if (flipY && StringUtils::CompareNoCase(flipY, "true") == 0)
    image.orientation = 3 - image.orientation; // either 3 or 2
  image.diffuse = XMLUtils::GetAttribute(pNode, "diffuse");
  image.diffuseColor.Parse(XMLUtils::GetAttribute(pNode, "colordiffuse"), 0);
  const char* background = pNode->Attribute("background");
  if (background && StringUtils::CompareNoCase(background, "true", 4) == 0)
    image.useLarge = true;
  const char* mipmap = pNode->Attribute("mipmap");
  image.m_mipmap = mipmap && StringUtils::CompareNoCase(mipmap, "true") == 0;
  const char* subpixel = pNode->Attribute("subpixel");
  image.m_subpixel = subpixel && StringUtils::CompareNoCase(subpixel, "true") == 0;
  image.filename = pNode->FirstChild() ? pNode->FirstChild()->Value() : "";
  return true;
}

void CGUIControlFactory::GetRectFromString(const std::string& string, CRect& rect)
{
  // format is rect="left[,top,right,bottom]"
  std::vector<std::string> strRect = StringUtils::Split(string, ',');
  if (strRect.size() == 1)
  {
    rect.x1 = (float)atof(strRect[0].c_str());
    rect.y1 = rect.x1;
    rect.x2 = rect.x1;
    rect.y2 = rect.x1;
  }
  else if (strRect.size() == 4)
  {
    rect.x1 = (float)atof(strRect[0].c_str());
    rect.y1 = (float)atof(strRect[1].c_str());
    rect.x2 = (float)atof(strRect[2].c_str());
    rect.y2 = (float)atof(strRect[3].c_str());
  }
}

bool CGUIControlFactory::GetAlignment(const tinyxml2::XMLNode* pRootNode,
                                      const char* strTag,
                                      uint32_t& alignment)
{
  const tinyxml2::XMLElement* pNode = pRootNode->FirstChildElement(strTag);
  if (!pNode || !pNode->FirstChild())
    return false;

  std::string strAlign = pNode->FirstChild()->Value();
  if (strAlign == "right" || strAlign == "bottom")
    alignment = XBFONT_RIGHT;
  else if (strAlign == "center")
    alignment = XBFONT_CENTER_X;
  else if (strAlign == "justify")
    alignment = XBFONT_JUSTIFIED;
  else if (strAlign == "start")
    alignment = XBFONT_START;
  else
    alignment = XBFONT_LEFT;
  return true;
}

bool CGUIControlFactory::GetLabelAlignmentY(const tinyxml2::XMLNode* pRootNode,
                                            const char* strTag,
                                            uint32_t& alignment)
{
  return GetAlignmentY(pRootNode, strTag, alignment, {0, 0, XBFONT_CENTER_Y, 0});
}

bool CGUIControlFactory::GetConditionalVisibility(const tinyxml2::XMLNode* control,
                                                  std::string& condition,
                                                  std::string& allowHiddenFocus)
{
  const tinyxml2::XMLElement* node = control->FirstChildElement("visible");
  if (!node)
    return false;
  std::vector<std::string> conditions;
  while (node)
  {
    const char* hidden = node->Attribute("allowhiddenfocus");
    if (hidden)
      allowHiddenFocus = hidden;
    // add to our condition string
    if (!node->NoChildren())
      conditions.emplace_back(node->FirstChild()->Value());
    node = node->NextSiblingElement("visible");
  }
  if (conditions.empty())
    return false;
  if (conditions.size() == 1)
    condition = conditions[0];
  else
  { // multiple conditions should be anded together
    condition = "[";
    for (unsigned int i = 0; i < conditions.size() - 1; i++)
      condition += conditions[i] + "] + [";
    condition += conditions[conditions.size() - 1] + "]";
  }
  return true;
}

bool CGUIControlFactory::GetConditionalVisibility(const tinyxml2::XMLNode* control,
                                                  std::string& condition)
{
  std::string allowHiddenFocus;
  return GetConditionalVisibility(control, condition, allowHiddenFocus);
}

bool CGUIControlFactory::GetAnimations(const tinyxml2::XMLNode* control,
                                       const CRect& rect,
                                       int context,
                                       std::vector<CAnimation>& animations)
{
  const tinyxml2::XMLElement* node = control->FirstChildElement("animation");
  bool ret = false;
  if (node)
    animations.clear();
  while (node)
  {
    ret = true;
    if (node->FirstChild())
    {
      CAnimation anim;
      anim.Create(node, rect, context);
      animations.push_back(anim);
      if (StringUtils::CompareNoCase(node->FirstChild()->Value(), "VisibleChange") == 0)
      { // add the hidden one as well
        tinyxml2::XMLDocument doc;
        tinyxml2::XMLElement* hidden = node->DeepClone(&doc)->ToElement();
        doc.InsertEndChild(hidden);
        hidden->FirstChild()->SetValue("hidden");
        const char* start = node->Attribute("start");
        const char* end = node->Attribute("end");
        if (start && end)
        {
          hidden->SetAttribute("end", start);
          hidden->SetAttribute("start", end);
        }
        else if (start)
          hidden->SetAttribute("end", start);
        else if (end)
          hidden->SetAttribute("start", end);
        CAnimation anim2;
        anim2.Create(hidden, rect, context);
        animations.push_back(anim2);
      }
    }
    node = node->NextSiblingElement("animation");
  }
  return ret;
}

bool CGUIControlFactory::GetActions(const tinyxml2::XMLNode* pRootNode,
                                    const char* strTag,
                                    CGUIAction& actions)
{
  actions.Reset();
  const tinyxml2::XMLElement* pElement = pRootNode->FirstChildElement(strTag);
  while (pElement)
  {
    if (pElement->FirstChild())
    {
      actions.Append(
          {XMLUtils::GetAttribute(pElement, "condition"), pElement->FirstChild()->Value()});
    }
    pElement = pElement->NextSiblingElement(strTag);
  }
  return actions.HasAnyActions();
}

bool CGUIControlFactory::GetHitRect(const tinyxml2::XMLNode* control,
                                    CRect& rect,
                                    const CRect& parentRect)
{
  const tinyxml2::XMLElement* node = control->FirstChildElement("hitrect");
  if (node)
  {
    rect.x1 = ParsePosition(node->Attribute("x"), parentRect.Width());
    rect.y1 = ParsePosition(node->Attribute("y"), parentRect.Height());
    if (node->Attribute("w"))
      rect.x2 = (float)atof(node->Attribute("w")) + rect.x1;
    else if (node->Attribute("right"))
      rect.x2 = std::min(ParsePosition(node->Attribute("right"), parentRect.Width()), rect.x1);
    if (node->Attribute("h"))
      rect.y2 = (float)atof(node->Attribute("h")) + rect.y1;
    else if (node->Attribute("bottom"))
      rect.y2 = std::min(ParsePosition(node->Attribute("bottom"), parentRect.Height()), rect.y1);
    return true;
  }
  return false;
}

bool CGUIControlFactory::GetScroller(const tinyxml2::XMLNode* control,
                                     const std::string& scrollerTag,
                                     CScroller& scroller)
{
  const tinyxml2::XMLElement* node = control->FirstChildElement(scrollerTag.c_str());
  if (node)
  {
    unsigned int scrollTime;
    if (XMLUtils::GetUInt(control, scrollerTag.c_str(), scrollTime))
    {
      scroller = CScroller(scrollTime, CAnimEffect::GetTweener(node));
      return true;
    }
  }
  return false;
}

bool CGUIControlFactory::GetColor(const tinyxml2::XMLNode* control,
                                  const char* strTag,
                                  KODI::UTILS::COLOR::Color& value)
{
  const tinyxml2::XMLElement* node = control->FirstChildElement(strTag);
  if (node && node->FirstChild())
  {
    value = CServiceBroker::GetGUI()->GetColorManager().GetColor(node->FirstChild()->Value());
    return true;
  }
  return false;
}

bool CGUIControlFactory::GetInfoColor(const tinyxml2::XMLNode* control,
                                      const char* strTag,
                                      GUIINFO::CGUIInfoColor& value,
                                      int parentID)
{
  const tinyxml2::XMLElement* node = control->FirstChildElement(strTag);
  if (node && node->FirstChild())
  {
    value.Parse(node->FirstChild()->Value(), parentID);
    return true;
  }
  return false;
}

void CGUIControlFactory::GetInfoLabel(const tinyxml2::XMLNode* pControlNode,
                                      const std::string& labelTag,
                                      GUIINFO::CGUIInfoLabel& infoLabel,
                                      int parentID)
{
  std::vector<GUIINFO::CGUIInfoLabel> labels;
  GetInfoLabels(pControlNode, labelTag, labels, parentID);
  if (!labels.empty())
    infoLabel = labels[0];
}

bool CGUIControlFactory::GetInfoLabelFromElement(const tinyxml2::XMLElement* element,
                                                 GUIINFO::CGUIInfoLabel& infoLabel,
                                                 int parentID)
{
  if (!element || !element->FirstChild())
    return false;

  std::string label = element->FirstChild()->Value();
  if (label.empty())
    return false;

  std::string fallback = XMLUtils::GetAttribute(element, "fallback");
  if (StringUtils::IsNaturalNumber(label))
    label = CGUIUtils::GetLocalizedString(std::atoi(label.c_str()));

  if (StringUtils::IsNaturalNumber(fallback))
    fallback = CGUIUtils::GetLocalizedString(std::atoi(fallback.c_str()));
  else
    g_charsetConverter.unknownToUTF8(fallback);
  infoLabel.SetLabel(label, fallback, parentID);
  return true;
}

void CGUIControlFactory::GetInfoLabels(const tinyxml2::XMLNode* pControlNode,
                                       const std::string& labelTag,
                                       std::vector<GUIINFO::CGUIInfoLabel>& infoLabels,
                                       int parentID)
{
  // we can have the following infolabels:
  // 1.  <number>1234</number> -> direct number
  // 2.  <label>number</label> -> lookup in localizestrings
  // 3.  <label fallback="blah">$LOCALIZE(blah) $INFO(blah)</label> -> infolabel with given fallback
  // 4.  <info>ListItem.Album</info> (uses <label> as fallback)
  int labelNumber = 0;
  if (XMLUtils::GetInt(pControlNode, "number", labelNumber))
  {
    std::string label = std::to_string(labelNumber);
    infoLabels.emplace_back(label);
    return; // done
  }
  const tinyxml2::XMLElement* labelNode = pControlNode->FirstChildElement(labelTag.c_str());
  while (labelNode)
  {
    GUIINFO::CGUIInfoLabel label;
    if (GetInfoLabelFromElement(labelNode, label, parentID))
      infoLabels.push_back(label);
    labelNode = labelNode->NextSiblingElement(labelTag.c_str());
  }
  const tinyxml2::XMLElement* infoNode = pControlNode->FirstChildElement("info");
  if (infoNode)
  { // <info> nodes override <label>'s (backward compatibility)
    std::string fallback;
    if (!infoLabels.empty())
      fallback = infoLabels[0].GetLabel(0);
    infoLabels.clear();
    while (infoNode)
    {
      if (infoNode->FirstChild())
      {
        std::string info = StringUtils::Format("$INFO[{}]", infoNode->FirstChild()->Value());
        infoLabels.emplace_back(info, fallback, parentID);
      }
      infoNode = infoNode->NextSiblingElement("info");
    }
  }
}

// Convert a string to a GUI label, by translating/parsing the label for localisable strings
std::string CGUIControlFactory::FilterLabel(const std::string& label)
{
  std::string viewLabel = label;
  if (StringUtils::IsNaturalNumber(viewLabel))
    viewLabel = CGUIUtils::GetLocalizedString(std::atoi(label.c_str()));
  else
    g_charsetConverter.unknownToUTF8(viewLabel);
  return viewLabel;
}

bool CGUIControlFactory::GetString(const tinyxml2::XMLNode* pRootNode,
                                   const char* strTag,
                                   std::string& text)
{
  if (!XMLUtils::GetString(pRootNode, strTag, text))
    return false;
  if (StringUtils::IsNaturalNumber(text))
    text = CGUIUtils::GetLocalizedString(std::atoi(text.c_str()));
  return true;
}

std::string CGUIControlFactory::GetType(const tinyxml2::XMLElement* pControlNode)
{
  std::string type = XMLUtils::GetAttribute(pControlNode, "type");
  if (type.empty()) // backward compatibility - not desired
    XMLUtils::GetString(pControlNode, "type", type);
  return type;
}

bool CGUIControlFactory::GetMovingSpeedConfig(
    const tinyxml2::XMLNode* pRootNode,
    const char* strTag,
    KODI::UTILS::MOVING_SPEED::MapEventConfig& movingSpeedCfg)
{
  const tinyxml2::XMLElement* msNode = pRootNode->FirstChildElement(strTag);
  if (!msNode)
    return false;

  float globalAccel{StringUtils::ToFloat(XMLUtils::GetAttribute(msNode, "acceleration"))};
  float globalMaxVel{StringUtils::ToFloat(XMLUtils::GetAttribute(msNode, "maxvelocity"))};
  uint32_t globalResetTimeout{
      StringUtils::ToUint32(XMLUtils::GetAttribute(msNode, "resettimeout"))};
  float globalDelta{StringUtils::ToFloat(XMLUtils::GetAttribute(msNode, "delta"))};

  for (const tinyxml2::XMLElement* configElement{msNode->FirstChildElement("eventconfig")};
       configElement; configElement = configElement->NextSiblingElement("eventconfig"))
  {
    const char* eventType = configElement->Attribute("type");
    if (!eventType)
    {
      CLog::LogF(LOGERROR, "Failed to parse XML \"eventconfig\" tag missing \"type\" attribute");
      continue;
    }

    const char* accelerationStr{configElement->Attribute("acceleration")};
    float acceleration = accelerationStr ? StringUtils::ToFloat(accelerationStr) : globalAccel;

    const char* maxVelocityStr{configElement->Attribute("maxvelocity")};
    float maxVelocity = maxVelocityStr ? StringUtils::ToFloat(maxVelocityStr) : globalMaxVel;

    const char* resetTimeoutStr{configElement->Attribute("resettimeout")};
    uint32_t resetTimeout =
        resetTimeoutStr ? StringUtils::ToUint32(resetTimeoutStr) : globalResetTimeout;

    const char* deltaStr{configElement->Attribute("delta")};
    float delta = deltaStr ? StringUtils::ToFloat(deltaStr) : globalDelta;

    KODI::UTILS::MOVING_SPEED::EventCfg eventCfg{acceleration, maxVelocity, resetTimeout, delta};
    movingSpeedCfg.emplace(KODI::UTILS::MOVING_SPEED::ParseEventType(eventType), eventCfg);
  }
  return true;
}

CGUIControl* CGUIControlFactory::Create(int parentID,
                                        const CRect& rect,
                                        const tinyxml2::XMLElement* pControlNode,
                                        bool insideContainer)
{
  // get the control type
  std::string strType = GetType(pControlNode);
  CGUIControl::GUICONTROLTYPES type = TranslateControlType(strType);

  int id = 0;
  float posX = 0, posY = 0;
  float width = 0, height = 0;
  float minHeight = 0, minWidth = 0;

  CGUIControl::ActionMap actions;

  int pageControl = 0;
  GUIINFO::CGUIInfoColor colorDiffuse(0xFFFFFFFF);
  GUIINFO::CGUIInfoColor colorBox(0xFF000000);
  int defaultControl = 0;
  bool defaultAlways = false;
  std::string strTmp;
  int singleInfo = 0;
  int singleInfo2 = 0;
  std::string strLabel;
  int iUrlSet = 0;
  std::string toggleSelect;

  float spinWidth = 16;
  float spinHeight = 16;
  float spinPosX = 0, spinPosY = 0;
  std::string strSubType;
  int iType = SPIN_CONTROL_TYPE_TEXT;
  int iMin = 0;
  int iMax = 100;
  int iInterval = 1;
  float fMin = 0.0f;
  float fMax = 1.0f;
  float fInterval = 0.1f;
  bool bReverse = true;
  bool bReveal = false;
  CTextureInfo textureBackground, textureLeft, textureRight, textureMid, textureOverlay;
  CTextureInfo textureNib, textureNibFocus, textureNibDisabled, textureBar, textureBarFocus,
      textureBarDisabled;
  CTextureInfo textureUp, textureDown;
  CTextureInfo textureUpFocus, textureDownFocus;
  CTextureInfo textureUpDisabled, textureDownDisabled;
  CTextureInfo texture, borderTexture;
  GUIINFO::CGUIInfoLabel textureFile;
  CTextureInfo textureFocus, textureNoFocus;
  CTextureInfo textureAltFocus, textureAltNoFocus;
  CTextureInfo textureRadioOnFocus, textureRadioOnNoFocus;
  CTextureInfo textureRadioOffFocus, textureRadioOffNoFocus;
  CTextureInfo textureRadioOnDisabled, textureRadioOffDisabled;
  CTextureInfo textureProgressIndicator;
  CTextureInfo textureColorMask, textureColorDisabledMask;

  GUIINFO::CGUIInfoLabel texturePath;
  CRect borderSize;

  float sliderWidth = 150, sliderHeight = 16;
  CPoint offset;

  bool bHasPath = false;
  CGUIAction clickActions;
  CGUIAction altclickActions;
  CGUIAction focusActions;
  CGUIAction unfocusActions;
  CGUIAction textChangeActions;
  std::string strTitle = "";
  std::string strRSSTags = "";

  float buttonGap = 5;
  int startMovement = 0;
  int endMovement = 0;
  FixedListAlignY fixedListAlignY = FixedListAlignY::CENTER;
  CAspectRatio aspect;
  std::string allowHiddenFocus;
  std::string enableCondition;

  std::vector<CAnimation> animations;

  CGUIControl::GUISCROLLVALUE scrollValue = CGUIControl::FOCUS;
  bool bPulse = true;
  unsigned int timePerImage = 0;
  unsigned int fadeTime = 0;
  unsigned int timeToPauseAtEnd = 0;
  bool randomized = false;
  bool loop = true;
  bool wrapMultiLine = false;
  ORIENTATION orientation = VERTICAL;
  bool showOnePage = true;
  bool scrollOut = true;
  int preloadItems = 0;

  CLabelInfo labelInfo, labelInfoMono;

  GUIINFO::CGUIInfoColor hitColor(0xFFFFFFFF);
  GUIINFO::CGUIInfoColor textColor3;
  GUIINFO::CGUIInfoColor headlineColor;

  float radioWidth = 0;
  float radioHeight = 0;
  float radioPosX = 0;
  float radioPosY = 0;

  float colorWidth = 0;
  float colorHeight = 0;
  float colorPosX = 0;
  float colorPosY = 0;

  std::string altLabel;
  std::string strLabel2;
  std::string action;

  int focusPosition = 0;
  int scrollTime = 200;
  int timeBlocks = 36;
  unsigned int minutesPerTimeBlock{CGUIEPGGridContainer::DEFAULT_MINUTES_PER_BLOCK};
  int rulerUnit = 12;
  bool useControlCoords = false;
  bool renderFocusedLast = false;

  CRect hitRect;
  CPoint camera;
  float stereo = 0.f;
  bool hasCamera = false;
  bool resetOnLabelChange = true;
  bool bPassword = false;
  std::string visibleCondition;

  KODI::UTILS::MOVING_SPEED::MapEventConfig movingSpeedCfg;

  /////////////////////////////////////////////////////////////////////////////
  // Read control properties from XML
  //

  if (pControlNode->QueryIntAttribute("id", &id) == tinyxml2::XML_NO_ATTRIBUTE)
    XMLUtils::GetInt(pControlNode, "id", id); // backward compatibility - not desired
  //! @todo Perhaps we should check here whether id is valid for focusable controls
  //! such as buttons etc.  For labels/fadelabels/images it does not matter

  GetAlignment(pControlNode, "align", labelInfo.align);
  if (!GetDimensions(pControlNode, "left", "right", "centerleft", "centerright", "width",
                     rect.Width(), posX, width, minWidth))
  { // didn't get 2 dimensions, so test for old <posx> as well
    if (GetPosition(pControlNode, "posx", rect.Width(), posX))
    { // <posx> available, so use it along with any hacks we used to support
      if (!insideContainer && type == CGUIControl::GUICONTROL_LABEL &&
          (labelInfo.align & XBFONT_RIGHT))
        posX -= width;
    }
    if (!width) // no width specified, so compute from parent
      width = std::max(rect.Width() - posX, 0.0f);
  }
  if (!GetDimensions(pControlNode, "top", "bottom", "centertop", "centerbottom", "height",
                     rect.Height(), posY, height, minHeight))
  {
    GetPosition(pControlNode, "posy", rect.Height(), posY);
    if (!height)
      height = std::max(rect.Height() - posY, 0.0f);
  }

  XMLUtils::GetFloat(pControlNode, "offsetx", offset.x);
  XMLUtils::GetFloat(pControlNode, "offsety", offset.y);

  hitRect.SetRect(posX, posY, posX + width, posY + height);
  GetHitRect(pControlNode, hitRect, rect);

  GetInfoColor(pControlNode, "hitrectcolor", hitColor, parentID);

  GetActions(pControlNode, "onup", actions[ACTION_MOVE_UP]);
  GetActions(pControlNode, "ondown", actions[ACTION_MOVE_DOWN]);
  GetActions(pControlNode, "onleft", actions[ACTION_MOVE_LEFT]);
  GetActions(pControlNode, "onright", actions[ACTION_MOVE_RIGHT]);
  GetActions(pControlNode, "onnext", actions[ACTION_NEXT_CONTROL]);
  GetActions(pControlNode, "onprev", actions[ACTION_PREV_CONTROL]);
  GetActions(pControlNode, "onback", actions[ACTION_NAV_BACK]);
  GetActions(pControlNode, "oninfo", actions[ACTION_SHOW_INFO]);

  if (XMLUtils::GetInt(pControlNode, "defaultcontrol", defaultControl))
  {
    const char* always = pControlNode->FirstChildElement("defaultcontrol")->Attribute("always");
    if (always && StringUtils::CompareNoCase(always, "true", 4) == 0)
      defaultAlways = true;
  }
  XMLUtils::GetInt(pControlNode, "pagecontrol", pageControl);

  GetInfoColor(pControlNode, "colordiffuse", colorDiffuse, parentID);
  GetInfoColor(pControlNode, "colorbox", colorBox, parentID);

  GetConditionalVisibility(pControlNode, visibleCondition, allowHiddenFocus);
  XMLUtils::GetString(pControlNode, "enable", enableCondition);

  CRect animRect(posX, posY, posX + width, posY + height);
  GetAnimations(pControlNode, animRect, parentID, animations);

  GetInfoColor(pControlNode, "textcolor", labelInfo.textColor, parentID);
  GetInfoColor(pControlNode, "focusedcolor", labelInfo.focusedColor, parentID);
  GetInfoColor(pControlNode, "disabledcolor", labelInfo.disabledColor, parentID);
  GetInfoColor(pControlNode, "shadowcolor", labelInfo.shadowColor, parentID);
  GetInfoColor(pControlNode, "selectedcolor", labelInfo.selectedColor, parentID);
  GetInfoColor(pControlNode, "invalidcolor", labelInfo.invalidColor, parentID);
  XMLUtils::GetFloat(pControlNode, "textoffsetx", labelInfo.offsetX);
  XMLUtils::GetFloat(pControlNode, "textoffsety", labelInfo.offsetY);
  int angle = 0; // use the negative angle to compensate for our vertically flipped cartesian plane
  if (XMLUtils::GetInt(pControlNode, "angle", angle))
    labelInfo.angle = (float)-angle;
  std::string strFont, strMonoFont;
  if (XMLUtils::GetString(pControlNode, "font", strFont))
    labelInfo.font = g_fontManager.GetFont(strFont);
  XMLUtils::GetString(pControlNode, "monofont", strMonoFont);
  uint32_t alignY = 0;
  if (GetLabelAlignmentY(pControlNode, "aligny", alignY))
    labelInfo.align |= alignY;
  // No attribute = center vertical alignment
  GetAlignmentY(pControlNode, "aligny", fixedListAlignY,
                {FixedListAlignY::CENTER, FixedListAlignY::TOP, FixedListAlignY::CENTER,
                 FixedListAlignY::BOTTOM});
  if (XMLUtils::GetFloat(pControlNode, "textwidth", labelInfo.width))
    labelInfo.align |= XBFONT_TRUNCATED;

  GetActions(pControlNode, "onclick", clickActions);
  GetActions(pControlNode, "ontextchange", textChangeActions);
  GetActions(pControlNode, "onfocus", focusActions);
  GetActions(pControlNode, "onunfocus", unfocusActions);
  focusActions.EnableSendThreadMessageMode();
  unfocusActions.EnableSendThreadMessageMode();
  GetActions(pControlNode, "altclick", altclickActions);

  std::string infoString;
  if (XMLUtils::GetString(pControlNode, "info", infoString))
    singleInfo = CServiceBroker::GetGUI()->GetInfoManager().TranslateString(infoString);
  if (XMLUtils::GetString(pControlNode, "info2", infoString))
    singleInfo2 = CServiceBroker::GetGUI()->GetInfoManager().TranslateString(infoString);

  GetTexture(pControlNode, "texturefocus", textureFocus);
  GetTexture(pControlNode, "texturenofocus", textureNoFocus);
  GetTexture(pControlNode, "alttexturefocus", textureAltFocus);
  GetTexture(pControlNode, "alttexturenofocus", textureAltNoFocus);

  XMLUtils::GetString(pControlNode, "usealttexture", toggleSelect);
  XMLUtils::GetString(pControlNode, "selected", toggleSelect);

  XMLUtils::GetBoolean(pControlNode, "haspath", bHasPath);

  GetTexture(pControlNode, "textureup", textureUp);
  GetTexture(pControlNode, "texturedown", textureDown);
  GetTexture(pControlNode, "textureupfocus", textureUpFocus);
  GetTexture(pControlNode, "texturedownfocus", textureDownFocus);
  GetTexture(pControlNode, "textureupdisabled", textureUpDisabled);
  GetTexture(pControlNode, "texturedowndisabled", textureDownDisabled);

  XMLUtils::GetFloat(pControlNode, "spinwidth", spinWidth);
  XMLUtils::GetFloat(pControlNode, "spinheight", spinHeight);
  XMLUtils::GetFloat(pControlNode, "spinposx", spinPosX);
  XMLUtils::GetFloat(pControlNode, "spinposy", spinPosY);

  XMLUtils::GetFloat(pControlNode, "sliderwidth", sliderWidth);
  XMLUtils::GetFloat(pControlNode, "sliderheight", sliderHeight);
  if (!GetTexture(pControlNode, "textureradioonfocus", textureRadioOnFocus) ||
      !GetTexture(pControlNode, "textureradioonnofocus", textureRadioOnNoFocus))
  {
    GetTexture(pControlNode, "textureradiofocus", textureRadioOnFocus); // backward compatibility
    GetTexture(pControlNode, "textureradioon", textureRadioOnFocus);
    textureRadioOnNoFocus = textureRadioOnFocus;
  }
  if (!GetTexture(pControlNode, "textureradioofffocus", textureRadioOffFocus) ||
      !GetTexture(pControlNode, "textureradiooffnofocus", textureRadioOffNoFocus))
  {
    GetTexture(pControlNode, "textureradionofocus", textureRadioOffFocus); // backward compatibility
    GetTexture(pControlNode, "textureradiooff", textureRadioOffFocus);
    textureRadioOffNoFocus = textureRadioOffFocus;
  }
  GetTexture(pControlNode, "textureradioondisabled", textureRadioOnDisabled);
  GetTexture(pControlNode, "textureradiooffdisabled", textureRadioOffDisabled);
  GetTexture(pControlNode, "texturesliderbackground", textureBackground);
  GetTexture(pControlNode, "texturesliderbar", textureBar);
  GetTexture(pControlNode, "texturesliderbarfocus", textureBarFocus);
  if (!GetTexture(pControlNode, "texturesliderbardisabled", textureBarDisabled))
    GetTexture(pControlNode, "texturesliderbar", textureBarDisabled); // backward compatibility
  GetTexture(pControlNode, "textureslidernib", textureNib);
  GetTexture(pControlNode, "textureslidernibfocus", textureNibFocus);
  if (!GetTexture(pControlNode, "textureslidernibdisabled", textureNibDisabled))
    GetTexture(pControlNode, "textureslidernib", textureNibDisabled); // backward compatibility

  GetTexture(pControlNode, "texturecolormask", textureColorMask);
  GetTexture(pControlNode, "texturecolordisabledmask", textureColorDisabledMask);

  XMLUtils::GetString(pControlNode, "title", strTitle);
  XMLUtils::GetString(pControlNode, "tagset", strRSSTags);
  GetInfoColor(pControlNode, "headlinecolor", headlineColor, parentID);
  GetInfoColor(pControlNode, "titlecolor", textColor3, parentID);

  if (XMLUtils::GetString(pControlNode, "subtype", strSubType))
  {
    StringUtils::ToLower(strSubType);

    if (strSubType == "int")
      iType = SPIN_CONTROL_TYPE_INT;
    else if (strSubType == "page")
      iType = SPIN_CONTROL_TYPE_PAGE;
    else if (strSubType == "float")
      iType = SPIN_CONTROL_TYPE_FLOAT;
    else
      iType = SPIN_CONTROL_TYPE_TEXT;
  }

  if (!GetIntRange(pControlNode, "range", iMin, iMax, iInterval))
  {
    GetFloatRange(pControlNode, "range", fMin, fMax, fInterval);
  }

  XMLUtils::GetBoolean(pControlNode, "reverse", bReverse);
  XMLUtils::GetBoolean(pControlNode, "reveal", bReveal);

  GetTexture(pControlNode, "texturebg", textureBackground);
  GetTexture(pControlNode, "lefttexture", textureLeft);
  GetTexture(pControlNode, "midtexture", textureMid);
  GetTexture(pControlNode, "righttexture", textureRight);
  GetTexture(pControlNode, "overlaytexture", textureOverlay);

  // the <texture> tag can be overridden by the <info> tag
  GetInfoTexture(pControlNode, "texture", texture, textureFile, parentID);

  GetTexture(pControlNode, "bordertexture", borderTexture);

  // fade label can have a whole bunch, but most just have one
  std::vector<GUIINFO::CGUIInfoLabel> infoLabels;
  GetInfoLabels(pControlNode, "label", infoLabels, parentID);

  GetString(pControlNode, "label", strLabel);
  GetString(pControlNode, "altlabel", altLabel);
  GetString(pControlNode, "label2", strLabel2);

  XMLUtils::GetBoolean(pControlNode, "wrapmultiline", wrapMultiLine);
  XMLUtils::GetInt(pControlNode, "urlset", iUrlSet);

  if (XMLUtils::GetString(pControlNode, "orientation", strTmp))
  {
    StringUtils::ToLower(strTmp);
    if (strTmp == "horizontal")
      orientation = HORIZONTAL;
  }
  XMLUtils::GetFloat(pControlNode, "itemgap", buttonGap);

  int movement = 0;
  XMLUtils::GetInt(pControlNode, "movement", movement);
  if (!XMLUtils::GetInt(pControlNode, "startmovement", startMovement))
    startMovement = movement;
  if (!XMLUtils::GetInt(pControlNode, "endmovement", endMovement))
    endMovement = movement;

  GetAspectRatio(pControlNode, "aspectratio", aspect);

  bool alwaysScroll;
  if (XMLUtils::GetBoolean(pControlNode, "scroll", alwaysScroll))
    scrollValue = alwaysScroll ? CGUIControl::ALWAYS : CGUIControl::NEVER;

  XMLUtils::GetBoolean(pControlNode, "pulseonselect", bPulse);
  XMLUtils::GetInt(pControlNode, "timeblocks", timeBlocks);
  XMLUtils::GetUInt(pControlNode, "minspertimeblock", minutesPerTimeBlock);
  XMLUtils::GetInt(pControlNode, "rulerunit", rulerUnit);
  GetTexture(pControlNode, "progresstexture", textureProgressIndicator);

  GetInfoTexture(pControlNode, "imagepath", texture, texturePath, parentID);

  XMLUtils::GetUInt(pControlNode, "timeperimage", timePerImage);
  XMLUtils::GetUInt(pControlNode, "fadetime", fadeTime);
  XMLUtils::GetUInt(pControlNode, "pauseatend", timeToPauseAtEnd);
  XMLUtils::GetBoolean(pControlNode, "randomize", randomized);
  XMLUtils::GetBoolean(pControlNode, "loop", loop);
  XMLUtils::GetBoolean(pControlNode, "scrollout", scrollOut);

  XMLUtils::GetFloat(pControlNode, "radiowidth", radioWidth);
  XMLUtils::GetFloat(pControlNode, "radioheight", radioHeight);
  XMLUtils::GetFloat(pControlNode, "radioposx", radioPosX);
  XMLUtils::GetFloat(pControlNode, "radioposy", radioPosY);

  XMLUtils::GetFloat(pControlNode, "colorwidth", colorWidth);
  XMLUtils::GetFloat(pControlNode, "colorheight", colorHeight);
  XMLUtils::GetFloat(pControlNode, "colorposx", colorPosX);
  XMLUtils::GetFloat(pControlNode, "colorposy", colorPosY);

  std::string borderStr;
  if (XMLUtils::GetString(pControlNode, "bordersize", borderStr))
    GetRectFromString(borderStr, borderSize);

  XMLUtils::GetBoolean(pControlNode, "showonepage", showOnePage);
  XMLUtils::GetInt(pControlNode, "focusposition", focusPosition);
  XMLUtils::GetInt(pControlNode, "scrolltime", scrollTime);
  XMLUtils::GetInt(pControlNode, "preloaditems", preloadItems, 0, 2);

  XMLUtils::GetBoolean(pControlNode, "usecontrolcoords", useControlCoords);
  XMLUtils::GetBoolean(pControlNode, "renderfocusedlast", renderFocusedLast);
  XMLUtils::GetBoolean(pControlNode, "resetonlabelchange", resetOnLabelChange);

  XMLUtils::GetBoolean(pControlNode, "password", bPassword);

  // view type
  VIEW_TYPE viewType = VIEW_TYPE_NONE;
  std::string viewLabel;

  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();

  if (type == CGUIControl::GUICONTAINER_PANEL)
  {
    viewType = VIEW_TYPE_ICON;
    viewLabel = localizeStrings.Get(536);
  }
  else if (type == CGUIControl::GUICONTAINER_LIST)
  {
    viewType = VIEW_TYPE_LIST;
    viewLabel = localizeStrings.Get(535);
  }
  else
  {
    viewType = VIEW_TYPE_WRAP;
    viewLabel = localizeStrings.Get(541);
  }
  const tinyxml2::XMLElement* itemElement = pControlNode->FirstChildElement("viewtype");
  if (itemElement && itemElement->FirstChild())
  {
    std::string type = itemElement->FirstChild()->Value();
    if (type == "list")
      viewType = VIEW_TYPE_LIST;
    else if (type == "icon")
      viewType = VIEW_TYPE_ICON;
    else if (type == "biglist")
      viewType = VIEW_TYPE_BIG_LIST;
    else if (type == "bigicon")
      viewType = VIEW_TYPE_BIG_ICON;
    else if (type == "wide")
      viewType = VIEW_TYPE_WIDE;
    else if (type == "bigwide")
      viewType = VIEW_TYPE_BIG_WIDE;
    else if (type == "wrap")
      viewType = VIEW_TYPE_WRAP;
    else if (type == "bigwrap")
      viewType = VIEW_TYPE_BIG_WRAP;
    else if (type == "info")
      viewType = VIEW_TYPE_INFO;
    else if (type == "biginfo")
      viewType = VIEW_TYPE_BIG_INFO;
    const char* label = itemElement->Attribute("label");
    if (label)
      viewLabel = GUIINFO::CGUIInfoLabel::GetLabel(FilterLabel(label), INFO::DEFAULT_CONTEXT);
  }

  const tinyxml2::XMLElement* cam = pControlNode->FirstChildElement("camera");
  if (cam)
  {
    hasCamera = true;
    camera.x = ParsePosition(cam->Attribute("x"), width);
    camera.y = ParsePosition(cam->Attribute("y"), height);
  }

  if (XMLUtils::GetFloat(pControlNode, "depth", stereo))
    stereo = std::max(-1.f, std::min(1.f, stereo));

  XMLUtils::GetInt(pControlNode, "scrollspeed", labelInfo.scrollSpeed);

  GetString(pControlNode, "scrollsuffix", labelInfo.scrollSuffix);

  XMLUtils::GetString(pControlNode, "action", action);

  GetMovingSpeedConfig(pControlNode, "movingspeed", movingSpeedCfg);

  /////////////////////////////////////////////////////////////////////////////
  // Instantiate a new control using the properties gathered above
  //

  CGUIControl* control = NULL;
  switch (type)
  {
    case CGUIControl::GUICONTROL_GROUP:
    {
      if (insideContainer)
      {
        control = new CGUIListGroup(parentID, id, posX, posY, width, height);
      }
      else
      {
        control = new CGUIControlGroup(parentID, id, posX, posY, width, height);
        static_cast<CGUIControlGroup*>(control)->SetDefaultControl(defaultControl, defaultAlways);
        static_cast<CGUIControlGroup*>(control)->SetRenderFocusedLast(renderFocusedLast);
      }
      break;
    }
    case CGUIControl::GUICONTROL_GROUPLIST:
    {
      CScroller scroller;
      GetScroller(pControlNode, "scrolltime", scroller);

      control =
          new CGUIControlGroupList(parentID, id, posX, posY, width, height, buttonGap, pageControl,
                                   orientation, useControlCoords, labelInfo.align, scroller);
      static_cast<CGUIControlGroup*>(control)->SetDefaultControl(defaultControl, defaultAlways);
      static_cast<CGUIControlGroup*>(control)->SetRenderFocusedLast(renderFocusedLast);
      static_cast<CGUIControlGroupList*>(control)->SetMinSize(minWidth, minHeight);

      break;
    }
    case CGUIControl::GUICONTROL_GROUPMASK:
    {
      control = new CGUIControlGroupMask(parentID, id, posX, posY, width, height);
      static_cast<CGUIControlGroupMask*>(control)->SetDefaultControl(defaultControl, defaultAlways);
      static_cast<CGUIControlGroupMask*>(control)->SetRenderFocusedLast(renderFocusedLast);
      break;
    }
    case CGUIControl::GUICONTROL_LABEL:
    {
      static const GUIINFO::CGUIInfoLabel empty;
      const GUIINFO::CGUIInfoLabel& content = !infoLabels.empty() ? infoLabels[0] : empty;
      if (insideContainer)
      { // inside lists we use CGUIListLabel
        control = new CGUIListLabel(parentID, id, posX, posY, width, height, labelInfo, content,
                                    scrollValue);
      }
      else
      {
        control = new CGUILabelControl(parentID, id, posX, posY, width, height, labelInfo,
                                       wrapMultiLine, bHasPath);
        static_cast<CGUILabelControl*>(control)->SetInfo(content);
        static_cast<CGUILabelControl*>(control)->SetWidthControl(
            minWidth, (scrollValue == CGUIControl::ALWAYS));
      }

      break;
    }
    case CGUIControl::GUICONTROL_EDIT:
    {
      control = new CGUIEditControl(parentID, id, posX, posY, width, height, textureFocus,
                                    textureNoFocus, labelInfo, strLabel);

      GUIINFO::CGUIInfoLabel hint_text;
      GetInfoLabel(pControlNode, "hinttext", hint_text, parentID);
      static_cast<CGUIEditControl*>(control)->SetHint(hint_text);

      if (bPassword)
        static_cast<CGUIEditControl*>(control)->SetInputType(CGUIEditControl::INPUT_TYPE_PASSWORD,
                                                             0);
      static_cast<CGUIEditControl*>(control)->SetTextChangeActions(textChangeActions);

      break;
    }
    case CGUIControl::GUICONTROL_VIDEO:
    {
      control = new CGUIVideoControl(parentID, id, posX, posY, width, height);
      break;
    }
    case CGUIControl::GUICONTROL_GAME:
    {
      control = new RETRO::CGUIGameControl(parentID, id, posX, posY, width, height);

      GUIINFO::CGUIInfoLabel videoFilter;
      GetInfoLabel(pControlNode, "videofilter", videoFilter, parentID);
      static_cast<RETRO::CGUIGameControl*>(control)->SetVideoFilter(videoFilter);

      GUIINFO::CGUIInfoLabel stretchMode;
      GetInfoLabel(pControlNode, "stretchmode", stretchMode, parentID);
      static_cast<RETRO::CGUIGameControl*>(control)->SetStretchMode(stretchMode);

      GUIINFO::CGUIInfoLabel rotation;
      GetInfoLabel(pControlNode, "rotation", rotation, parentID);
      static_cast<RETRO::CGUIGameControl*>(control)->SetRotation(rotation);

      break;
    }
    case CGUIControl::GUICONTROL_FADELABEL:
    {
      control =
          new CGUIFadeLabelControl(parentID, id, posX, posY, width, height, labelInfo, scrollOut,
                                   timeToPauseAtEnd, resetOnLabelChange, randomized);

      static_cast<CGUIFadeLabelControl*>(control)->SetInfo(infoLabels);

      // check whether or not a scroll tag was specified.
      if (scrollValue != CGUIControl::FOCUS)
        static_cast<CGUIFadeLabelControl*>(control)->SetScrolling(scrollValue ==
                                                                  CGUIControl::ALWAYS);

      break;
    }
    case CGUIControl::GUICONTROL_RSS:
    {
      control = new CGUIRSSControl(parentID, id, posX, posY, width, height, labelInfo, textColor3,
                                   headlineColor, strRSSTags);
      RssUrls::const_iterator iter = CRssManager::GetInstance().GetUrls().find(iUrlSet);
      if (iter != CRssManager::GetInstance().GetUrls().end())
        static_cast<CGUIRSSControl*>(control)->SetUrlSet(iUrlSet);

      break;
    }
    case CGUIControl::GUICONTROL_BUTTON:
    {
      control = new CGUIButtonControl(parentID, id, posX, posY, width, height, textureFocus,
                                      textureNoFocus, labelInfo, wrapMultiLine);

      CGUIButtonControl* bcontrol = static_cast<CGUIButtonControl*>(control);
      bcontrol->SetLabel(strLabel);
      bcontrol->SetLabel2(strLabel2);
      bcontrol->SetMinWidth(minWidth);
      bcontrol->SetClickActions(clickActions);
      bcontrol->SetFocusActions(focusActions);
      bcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTROL_TOGGLEBUTTON:
    {
      control = new CGUIToggleButtonControl(parentID, id, posX, posY, width, height, textureFocus,
                                            textureNoFocus, textureAltFocus, textureAltNoFocus,
                                            labelInfo, wrapMultiLine);

      CGUIToggleButtonControl* tcontrol = static_cast<CGUIToggleButtonControl*>(control);
      tcontrol->SetLabel(strLabel);
      tcontrol->SetAltLabel(altLabel);
      tcontrol->SetMinWidth(minWidth);
      tcontrol->SetClickActions(clickActions);
      tcontrol->SetAltClickActions(altclickActions);
      tcontrol->SetFocusActions(focusActions);
      tcontrol->SetUnFocusActions(unfocusActions);
      tcontrol->SetToggleSelect(toggleSelect);

      break;
    }
    case CGUIControl::GUICONTROL_RADIO:
    {
      control = new CGUIRadioButtonControl(
          parentID, id, posX, posY, width, height, textureFocus, textureNoFocus, labelInfo,
          textureRadioOnFocus, textureRadioOnNoFocus, textureRadioOffFocus, textureRadioOffNoFocus,
          textureRadioOnDisabled, textureRadioOffDisabled);

      CGUIRadioButtonControl* rcontrol = static_cast<CGUIRadioButtonControl*>(control);
      rcontrol->SetLabel(strLabel);
      rcontrol->SetLabel2(strLabel2);
      rcontrol->SetRadioDimensions(radioPosX, radioPosY, radioWidth, radioHeight);
      rcontrol->SetToggleSelect(toggleSelect);
      rcontrol->SetClickActions(clickActions);
      rcontrol->SetFocusActions(focusActions);
      rcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTROL_SPIN:
    {
      control = new CGUISpinControl(parentID, id, posX, posY, width, height, textureUp, textureDown,
                                    textureUpFocus, textureDownFocus, textureUpDisabled,
                                    textureDownDisabled, labelInfo, iType);

      CGUISpinControl* scontrol = static_cast<CGUISpinControl*>(control);
      scontrol->SetReverse(bReverse);

      if (iType == SPIN_CONTROL_TYPE_INT)
      {
        scontrol->SetRange(iMin, iMax);
      }
      else if (iType == SPIN_CONTROL_TYPE_PAGE)
      {
        scontrol->SetRange(iMin, iMax);
        scontrol->SetShowRange(true);
        scontrol->SetReverse(false);
        scontrol->SetShowOnePage(showOnePage);
      }
      else if (iType == SPIN_CONTROL_TYPE_FLOAT)
      {
        scontrol->SetFloatRange(fMin, fMax);
        scontrol->SetFloatInterval(fInterval);
      }

      break;
    }
    case CGUIControl::GUICONTROL_SLIDER:
    {
      control = new CGUISliderControl(
          parentID, id, posX, posY, width, height, textureBar, textureBarDisabled, textureNib,
          textureNibFocus, textureNibDisabled, SLIDER_CONTROL_TYPE_PERCENTAGE, orientation);

      static_cast<CGUISliderControl*>(control)->SetInfo(singleInfo);
      static_cast<CGUISliderControl*>(control)->SetAction(action);

      break;
    }
    case CGUIControl::GUICONTROL_SETTINGS_SLIDER:
    {
      control = new CGUISettingsSliderControl(
          parentID, id, posX, posY, width, height, sliderWidth, sliderHeight, textureFocus,
          textureNoFocus, textureBar, textureBarDisabled, textureNib, textureNibFocus,
          textureNibDisabled, labelInfo, SLIDER_CONTROL_TYPE_PERCENTAGE);

      static_cast<CGUISettingsSliderControl*>(control)->SetText(strLabel);
      static_cast<CGUISettingsSliderControl*>(control)->SetInfo(singleInfo);

      break;
    }
    case CGUIControl::GUICONTROL_SCROLLBAR:
    {
      control = new GUIScrollBarControl(parentID, id, posX, posY, width, height, textureBackground,
                                        textureBar, textureBarFocus, textureNib, textureNibFocus,
                                        orientation, showOnePage);
      break;
    }
    case CGUIControl::GUICONTROL_PROGRESS:
    {
      control =
          new CGUIProgressControl(parentID, id, posX, posY, width, height, textureBackground,
                                  textureLeft, textureMid, textureRight, textureOverlay, bReveal);

      static_cast<CGUIProgressControl*>(control)->SetInfo(singleInfo, singleInfo2);

      break;
    }
    case CGUIControl::GUICONTROL_RANGES:
    {
      control =
          new CGUIRangesControl(parentID, id, posX, posY, width, height, textureBackground,
                                textureLeft, textureMid, textureRight, textureOverlay, singleInfo);
      break;
    }
    case CGUIControl::GUICONTROL_IMAGE:
    {
      // use a bordered texture if we have <bordersize> or <bordertexture> specified.
      if (borderTexture.filename.empty() && borderStr.empty())
        control = new CGUIImage(parentID, id, posX, posY, width, height, texture);
      else
        control = new CGUIBorderedImage(parentID, id, posX, posY, width, height, texture,
                                        borderTexture, borderSize);
      CGUIImage* icontrol = static_cast<CGUIImage*>(control);
      icontrol->SetInfo(textureFile);
      icontrol->SetAspectRatio(aspect);
      icontrol->SetCrossFade(fadeTime);

      // Set image filter
      GUIINFO::CGUIInfoLabel imageFilter;
      GetInfoLabel(pControlNode, "imagefilter", imageFilter, parentID);
      icontrol->SetImageFilter(imageFilter);

      // Set diffuse filter
      GUIINFO::CGUIInfoLabel diffuseFilter;
      GetInfoLabel(pControlNode, "diffusefilter", diffuseFilter, parentID);
      icontrol->SetDiffuseFilter(diffuseFilter);

      break;
    }
    case CGUIControl::GUICONTROL_MULTI_IMAGE:
    {
      control = new CGUIMultiImage(parentID, id, posX, posY, width, height, texture, timePerImage,
                                   fadeTime, randomized, loop, timeToPauseAtEnd);
      static_cast<CGUIMultiImage*>(control)->SetInfo(texturePath);
      static_cast<CGUIMultiImage*>(control)->SetAspectRatio(aspect);

      break;
    }
    case CGUIControl::GUICONTAINER_LIST:
    {
      CScroller scroller;
      GetScroller(pControlNode, "scrolltime", scroller);

      control = new CGUIListContainer(parentID, id, posX, posY, width, height, orientation,
                                      scroller, preloadItems);
      CGUIListContainer* lcontrol = static_cast<CGUIListContainer*>(control);
      lcontrol->LoadLayout(pControlNode);
      lcontrol->LoadListProvider(pControlNode, defaultControl, defaultAlways);
      lcontrol->SetType(viewType, viewLabel);
      lcontrol->SetPageControl(pageControl);
      lcontrol->SetRenderOffset(offset);
      lcontrol->SetAutoScrolling(pControlNode);
      lcontrol->SetClickActions(clickActions);
      lcontrol->SetFocusActions(focusActions);
      lcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTAINER_WRAPLIST:
    {
      CScroller scroller;
      GetScroller(pControlNode, "scrolltime", scroller);

      control = new CGUIWrappingListContainer(parentID, id, posX, posY, width, height, orientation,
                                              scroller, preloadItems, focusPosition);
      CGUIWrappingListContainer* wcontrol = static_cast<CGUIWrappingListContainer*>(control);
      wcontrol->LoadLayout(pControlNode);
      wcontrol->LoadListProvider(pControlNode, defaultControl, defaultAlways);
      wcontrol->SetType(viewType, viewLabel);
      wcontrol->SetPageControl(pageControl);
      wcontrol->SetRenderOffset(offset);
      wcontrol->SetAutoScrolling(pControlNode);
      wcontrol->SetClickActions(clickActions);
      wcontrol->SetFocusActions(focusActions);
      wcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTAINER_EPGGRID:
    {
      auto* epgGridContainer = new CGUIEPGGridContainer(
          parentID, id, posX, posY, width, height, orientation, scrollTime, preloadItems,
          timeBlocks, minutesPerTimeBlock, rulerUnit, textureProgressIndicator);
      control = epgGridContainer;
      epgGridContainer->LoadLayout(pControlNode);
      epgGridContainer->SetRenderOffset(offset);
      epgGridContainer->SetType(viewType, viewLabel);
      epgGridContainer->SetPageControl(pageControl);

      break;
    }
    case CGUIControl::GUICONTAINER_FIXEDLIST:
    {
      CScroller scroller;
      GetScroller(pControlNode, "scrolltime", scroller);

      control = new CGUIFixedListContainer(parentID, id, posX, posY, width, height, orientation,
                                           scroller, preloadItems, focusPosition, startMovement,
                                           endMovement, fixedListAlignY);
      CGUIFixedListContainer* fcontrol = static_cast<CGUIFixedListContainer*>(control);
      fcontrol->LoadLayout(pControlNode);
      fcontrol->LoadListProvider(pControlNode, defaultControl, defaultAlways);
      fcontrol->SetType(viewType, viewLabel);
      fcontrol->SetPageControl(pageControl);
      fcontrol->SetRenderOffset(offset);
      fcontrol->SetAutoScrolling(pControlNode);
      fcontrol->SetClickActions(clickActions);
      fcontrol->SetFocusActions(focusActions);
      fcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTAINER_PANEL:
    {
      CScroller scroller;
      GetScroller(pControlNode, "scrolltime", scroller);

      control = new CGUIPanelContainer(parentID, id, posX, posY, width, height, orientation,
                                       scroller, preloadItems);
      CGUIPanelContainer* pcontrol = static_cast<CGUIPanelContainer*>(control);
      pcontrol->LoadLayout(pControlNode);
      pcontrol->LoadListProvider(pControlNode, defaultControl, defaultAlways);
      pcontrol->SetType(viewType, viewLabel);
      pcontrol->SetPageControl(pageControl);
      pcontrol->SetRenderOffset(offset);
      pcontrol->SetAutoScrolling(pControlNode);
      pcontrol->SetClickActions(clickActions);
      pcontrol->SetFocusActions(focusActions);
      pcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTROL_TEXTBOX:
    {
      if (!strMonoFont.empty())
      {
        labelInfoMono = labelInfo;
        labelInfoMono.font = g_fontManager.GetFont(strMonoFont);
      }
      control = new CGUITextBox(parentID, id, posX, posY, width, height, labelInfo, scrollTime,
                                strMonoFont.empty() ? nullptr : &labelInfoMono);

      CGUITextBox* tcontrol = static_cast<CGUITextBox*>(control);

      bool resetOnLoad = false;
      XMLUtils::GetBoolean(pControlNode, "resetonload", resetOnLoad);
      tcontrol->SetResetOnLoad(resetOnLoad);
      tcontrol->SetPageControl(pageControl);
      if (!infoLabels.empty())
        tcontrol->SetInfo(infoLabels[0]);
      tcontrol->SetAutoScrolling(pControlNode);
      tcontrol->SetMinHeight(minHeight);

      break;
    }
    case CGUIControl::GUICONTROL_MOVER:
    {
      control = new CGUIMoverControl(parentID, id, posX, posY, width, height, textureFocus,
                                     textureNoFocus, movingSpeedCfg);
      break;
    }
    case CGUIControl::GUICONTROL_RESIZE:
    {
      control = new CGUIResizeControl(parentID, id, posX, posY, width, height, textureFocus,
                                      textureNoFocus, movingSpeedCfg);
      break;
    }
    case CGUIControl::GUICONTROL_SPINEX:
    {
      control = new CGUISpinControlEx(parentID, id, posX, posY, width, height, spinWidth,
                                      spinHeight, labelInfo, textureFocus, textureNoFocus,
                                      textureUp, textureDown, textureUpFocus, textureDownFocus,
                                      textureUpDisabled, textureDownDisabled, labelInfo, iType);

      CGUISpinControlEx* scontrol = static_cast<CGUISpinControlEx*>(control);
      scontrol->SetSpinPosition(spinPosX);
      scontrol->SetText(strLabel);
      scontrol->SetReverse(bReverse);

      break;
    }
    case CGUIControl::GUICONTROL_VISUALISATION:
    {
      control = new CGUIVisualisationControl(parentID, id, posX, posY, width, height);
      break;
    }
    case CGUIControl::GUICONTROL_RENDERADDON:
    {
      control = new CGUIRenderingControl(parentID, id, posX, posY, width, height);
      break;
    }
    case CGUIControl::GUICONTROL_GAMECONTROLLER:
    {
      control = new GAME::CGUIGameController(parentID, id, posX, posY, width, height, texture);

      GAME::CGUIGameController* gcontrol = static_cast<GAME::CGUIGameController*>(control);

      // Set texture
      gcontrol->SetInfo(textureFile);

      // Set aspect ratio
      gcontrol->SetAspectRatio(aspect);

      // Set controller ID
      GUIINFO::CGUIInfoLabel controllerId;
      GetInfoLabel(pControlNode, "controllerid", controllerId, parentID);
      gcontrol->SetControllerID(controllerId);

      // Set controller address
      GUIINFO::CGUIInfoLabel controllerAddress;
      GetInfoLabel(pControlNode, "controlleraddress", controllerAddress, parentID);
      gcontrol->SetControllerAddress(controllerAddress);

      // Set controller diffuse color
      GUIINFO::CGUIInfoColor controllerDiffuse(0xFFFFFFFF);
      GetInfoColor(pControlNode, "controllerdiffuse", controllerDiffuse, parentID);
      gcontrol->SetControllerDiffuse(controllerDiffuse);

      // Set port address
      GUIINFO::CGUIInfoLabel portAddress;
      GetInfoLabel(pControlNode, "portaddress", portAddress, parentID);
      gcontrol->SetPortAddress(portAddress);

      // Set peripheral location
      GUIINFO::CGUIInfoLabel peripheralLocation;
      GetInfoLabel(pControlNode, "peripherallocation", peripheralLocation, parentID);
      gcontrol->SetPeripheralLocation(peripheralLocation);

      break;
    }
    case CGUIControl::GUICONTROL_GAMECONTROLLERLIST:
    {
      CScroller scroller;
      GetScroller(pControlNode, "scrolltime", scroller);

      control = new GAME::CGUIGameControllerList(parentID, id, posX, posY, width, height,
                                                 orientation, labelInfo.align, scroller);

      GAME::CGUIGameControllerList* lcontrol = static_cast<GAME::CGUIGameControllerList*>(control);

      lcontrol->LoadLayout(pControlNode);
      lcontrol->LoadListProvider(pControlNode, defaultControl, defaultAlways);
      lcontrol->SetType(viewType, viewLabel);
      lcontrol->SetPageControl(pageControl);
      lcontrol->SetRenderOffset(offset);
      lcontrol->SetAutoScrolling(pControlNode);
      lcontrol->SetClickActions(clickActions);
      lcontrol->SetFocusActions(focusActions);
      lcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    case CGUIControl::GUICONTROL_COLORBUTTON:
    {
      control = new CGUIColorButtonControl(parentID, id, posX, posY, width, height, textureFocus,
                                           textureNoFocus, labelInfo, textureColorMask,
                                           textureColorDisabledMask);

      CGUIColorButtonControl* rcontrol = static_cast<CGUIColorButtonControl*>(control);
      rcontrol->SetLabel(strLabel);
      rcontrol->SetImageBoxColor(colorBox);
      rcontrol->SetColorDimensions(colorPosX, colorPosY, colorWidth, colorHeight);
      rcontrol->SetClickActions(clickActions);
      rcontrol->SetFocusActions(focusActions);
      rcontrol->SetUnFocusActions(unfocusActions);

      break;
    }
    default:
      break;
  }

  // things that apply to all controls
  if (control)
  {
    control->SetHitRect(hitRect, hitColor);
    control->SetVisibleCondition(visibleCondition, allowHiddenFocus);
    control->SetEnableCondition(enableCondition);
    control->SetAnimations(animations);
    control->SetColorDiffuse(colorDiffuse);
    control->SetActions(actions);
    control->SetPulseOnSelect(bPulse);
    if (hasCamera)
      control->SetCamera(camera);
    control->SetStereoFactor(stereo);
  }
  return control;
}
