/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUILabel.h"

#include "GUIControl.h"

#include <algorithm>
#include <limits>

CGUILabel::CGUILabel(float posX,
                     float posY,
                     float width,
                     float height,
                     const CLabelInfo& labelInfo,
                     CGUILabel::OVER_FLOW overflow)
  : m_label(labelInfo),
    m_textLayout(labelInfo.font, overflow == OVER_FLOW_WRAP, height),
    m_scrolling(overflow == OVER_FLOW_SCROLL),
    m_overflowType(overflow),
    m_scrollInfo(0, labelInfo.scrollSpeed, labelInfo.scrollSuffix),
    m_renderRect(),
    m_maxRect(posX, posY, posX + width, posY + height)
{
}

CGUILabel::CGUILabel(const CGUILabel& label)
  : m_label(label.m_label),
    m_textLayout(label.m_textLayout),
    m_scrolling(label.m_scrolling),
    m_overflowType(label.m_overflowType),
    m_scrollInfo(label.m_scrollInfo),
    m_renderRect(label.m_renderRect),
    m_maxRect(label.m_maxRect),
    m_minWidth(label.m_minWidth),
    m_invalid(label.m_invalid),
    m_color(label.m_color),
    m_maxScrollLoops(label.m_maxScrollLoops)
{
}

bool CGUILabel::SetScrolling(bool scrolling)
{
  bool changed = m_scrolling != scrolling;

  m_scrolling = scrolling;
  if (changed)
    m_scrollInfo.Reset();

  return changed;
}

void CGUILabel::SetLabelFont(CGUIFont* font)
{
  m_label.font = font;
  m_textLayout.SetFont(font);
}

bool CGUILabel::SetOverflow(OVER_FLOW overflow)
{
  bool changed = m_overflowType != overflow;

  m_overflowType = overflow;

  return changed;
}

bool CGUILabel::SetColor(CGUILabel::COLOR color)
{
  bool changed = m_color != color;

  m_color = color;

  return changed;
}

KODI::UTILS::COLOR::Color CGUILabel::GetColor() const
{
  switch (m_color)
  {
    case COLOR_SELECTED:
      return m_label.selectedColor;
    case COLOR_DISABLED:
      return m_label.disabledColor;
    case COLOR_FOCUSED:
      return m_label.focusedColor ? m_label.focusedColor : m_label.textColor;
    case COLOR_INVALID:
      return m_label.invalidColor ? m_label.invalidColor : m_label.textColor;
    default:
      break;
  }
  return m_label.textColor;
}

void CGUILabel::Process(unsigned int currentTime, CGUIControl& control)
{
  bool overFlows = (m_renderRect.Width() + 0.5f < m_textLayout.GetTextWidth()); // 0.5f to deal with floating point rounding issues
  bool renderSolid = (m_color == COLOR_DISABLED);

  if (overFlows && m_scrolling && !renderSolid)
  {
    if (m_maxScrollLoops < m_scrollInfo.m_loopCount)
    {
      SetScrolling(false);
      return;
    }

    const CScrollInfo::FrameTime now{currentTime};
    if (!m_scrollInfo.m_waitStart)
      m_scrollInfo.m_waitStart = now;
    if (now - *m_scrollInfo.m_waitStart < CScrollInfo::DEFAULT_SCROLL_DELAY)
      control.MarkDirtyRegion(CGUIControl::DIRTY_STATE_CHILD);
    else if (m_textLayout.UpdateScrollinfo(m_scrollInfo))
      control.MarkDirtyRegion();
  }
}

void CGUILabel::Render()
{
  KODI::UTILS::COLOR::Color color = GetColor();
  bool renderSolid = (m_color == COLOR_DISABLED);
  bool overFlows = (m_renderRect.Width() + 0.5f < m_textLayout.GetTextWidth()); // 0.5f to deal with floating point rounding issues
  if (overFlows && m_scrolling && !renderSolid)
    m_textLayout.RenderScrolling(m_renderRect.x1, m_renderRect.y1, m_label.angle, color, m_label.shadowColor, 0, m_renderRect.Width(), m_scrollInfo);
  else
  {
    float posX = m_renderRect.x1;
    float posY = m_renderRect.y1;
    uint32_t align = 0;
    if (!overFlows)
    { // hack for centered multiline text, as GUITextLayout::Render() treats posX as
      // center edge of the text (see GUIFontTTF::DrawTextInternal), and this has already been taken care of
      // in UpdateRenderRect(), but we wish to still pass the horizontal alignment info through (so that multiline text
      // is aligned correctly), so we must undo the UpdateRenderRect() changes for horizontal alignment.
      if (m_label.align & XBFONT_CENTER_X)
        posX += m_renderRect.Width() * 0.5f;
      if (m_label.align & XBFONT_CENTER_Y) // need to pass a centered Y so that <angle> will rotate around the correct point.
        posY += m_renderRect.Height() * 0.5f;
      align = m_label.align;
    }
    else
    {
      if (m_overflowType == OVER_FLOW_TRUNCATE_LEFT)
        align |= XBFONT_TRUNCATED_LEFT;
      else
        align |= XBFONT_TRUNCATED;

      align |= m_label.align & (XBFONT_RIGHT | XBFONT_START);

      if (m_label.align & XBFONT_CENTER_X)
      {
        posX += m_renderRect.Width() * 0.5f; // hack for centered multiline text, same of above
        align |= XBFONT_CENTER_X;
      }
    }
    m_textLayout.Render(posX, posY, m_label.angle, color, m_label.shadowColor, align, m_overflowType == OVER_FLOW_CLIP ? m_textLayout.GetTextWidth() : m_renderRect.Width(), renderSolid);
  }
}

void CGUILabel::SetInvalid()
{
  m_invalid = true;
}

bool CGUILabel::UpdateColors()
{
  return m_label.UpdateColors();
}

bool CGUILabel::SetMaxRect(float x, float y, float w, float h)
{
  CRect oldRect = m_maxRect;

  m_maxRect.SetRect(x, y, x + w, y + h);
  UpdateRenderRect();

  return oldRect != m_maxRect;
}

void CGUILabel::SetMinWidth(float minWidth)
{
  m_minWidth = minWidth;
  UpdateRenderRect();
}

bool CGUILabel::SetAlign(uint32_t align)
{
  bool changed = m_label.align != align;

  m_label.align = align;
  UpdateRenderRect();

  return changed;
}

bool CGUILabel::SetStyledText(const vecText& text,
                              const std::vector<KODI::UTILS::COLOR::Color>& colors)
{
  m_textLayout.UpdateStyled(text, colors, m_maxRect.Width());
  m_invalid = false;
  return true;
}

bool CGUILabel::SetText(const std::string &label)
{
  if (m_textLayout.Update(label, m_maxRect.Width(), m_invalid))
  { // needed an update - reset scrolling and update our text layout
    m_scrollInfo.Reset();
    UpdateRenderRect();
    m_invalid = false;
    return true;
  }
  else
    return false;
}

bool CGUILabel::SetTextW(const std::wstring &label)
{
  if (m_textLayout.UpdateW(label, m_maxRect.Width(), m_invalid))
  {
    m_scrollInfo.Reset();
    UpdateRenderRect();
    m_invalid = false;
    return true;
  }
  else
    return false;
}

void CGUILabel::UpdateRenderRect()
{
  // recalculate our text layout
  float width, height;
  m_textLayout.GetTextExtent(width, height);
  float unusedWidth = 0; // less than 0 if the minimum is wider than the maximum rectangle
  if (m_label.align & XBFONT_START && m_minWidth > 0)
  {
    const float usedWidth = std::min(width + 2 * m_label.offsetX, m_maxRect.Width());
    unusedWidth = m_maxRect.Width() - std::max(usedWidth, m_minWidth);
  }
  width = std::min(width, GetMaxWidth());
  if (m_label.align & XBFONT_START && m_textLayout.HasBothDirections())
    width = std::max(width, GetMaxWidth() - unusedWidth); // paragraphs are at different edges
  if (m_label.align & XBFONT_CENTER_Y)
    m_renderRect.y1 = m_maxRect.y1 + (m_maxRect.Height() - height) * 0.5f;
  else
    m_renderRect.y1 = m_maxRect.y1 + m_label.offsetY;
  if (CGUITextLayout::ResolveAlignment(m_label.align, m_textLayout.IsRightToLeft()) & XBFONT_RIGHT)
    m_renderRect.x1 = m_maxRect.x2 - unusedWidth - width - m_label.offsetX;
  else if (m_label.align & XBFONT_CENTER_X)
    m_renderRect.x1 = m_maxRect.x1 + (m_maxRect.Width() - width) * 0.5f;
  else
    m_renderRect.x1 = m_maxRect.x1 + m_label.offsetX;
  m_renderRect.x2 = m_renderRect.x1 + width;
  m_renderRect.y2 = m_renderRect.y1 + height;
}

float CGUILabel::GetMaxWidth() const
{
  if (m_label.width) return m_label.width;
  return m_maxRect.Width() - 2*m_label.offsetX;
}

bool CGUILabel::CheckAndCorrectOverlap(CGUILabel &label1, CGUILabel &label2)
{
  CRect rect(label1.m_renderRect);
  if (rect.Intersect(label2.m_renderRect).IsEmpty())
    return false; // nothing to do (though it could potentially encroach on the min_space requirement)

  static constexpr float min_space = 10;
  const uint32_t align1 =
      CGUITextLayout::ResolveAlignment(label1.m_label.align, label1.m_textLayout.IsRightToLeft());
  const uint32_t align2 =
      CGUITextLayout::ResolveAlignment(label2.m_label.align, label2.m_textLayout.IsRightToLeft());
  const bool isStart1 = label1.m_label.align & XBFONT_START;
  const bool isStart2 = label2.m_label.align & XBFONT_START;
  if (isStart1 != isStart2 && align1 & XBFONT_RIGHT && align2 & XBFONT_RIGHT)
  {
    // right-to-left text begins at the edge where the other label is: it goes to the left of that
    CGUILabel& text = isStart1 ? label1 : label2;
    CGUILabel& other = isStart1 ? label2 : label1;
    const float left = text.m_maxRect.x1 + text.m_label.offsetX;
    const float width = text.m_renderRect.Width();
    float space = min_space;
    if (left + width + space > other.m_renderRect.x1 + 0.5f) // 0.5f as in Process()
    { // no room for both: they are cut as a left aligned text and a right aligned one are
      const float chopPoint =
          (text.m_maxRect.x1 + text.GetMaxWidth() + other.m_maxRect.x2 - other.GetMaxWidth()) *
          0.5f;
      space = 2 * min_space;
      other.m_renderRect.x1 = std::max(other.m_renderRect.x1,
                                       std::min(chopPoint, left + width + min_space) + min_space);
    }
    text.m_renderRect.x2 = other.m_renderRect.x1 - space;
    text.m_renderRect.x1 = std::max(left, text.m_renderRect.x2 - width);
    return true;
  }

  // overlap vertically and horizontally - check alignment
  CGUILabel &left = label1.m_renderRect.x1 <= label2.m_renderRect.x1 ? label1 : label2;
  CGUILabel &right = label1.m_renderRect.x1 <= label2.m_renderRect.x1 ? label2 : label1;
  const uint32_t leftAlign = &left == &label1 ? align1 : align2;
  const uint32_t rightAlign = &right == &label1 ? align1 : align2;
  if ((leftAlign & 3) == 0 && rightAlign & XBFONT_RIGHT)
  {
    float chopPoint = (left.m_maxRect.x1 + left.GetMaxWidth() + right.m_maxRect.x2 - right.GetMaxWidth()) * 0.5f;
    // [1       [2...[2  1].|..........1]         2]
    // [1       [2.....[2   |      1]..1]         2]
    // [1       [2..........|.[2   1]..1]         2]
    if (right.m_renderRect.x1 > chopPoint)
      chopPoint = right.m_renderRect.x1 - min_space;
    else if (left.m_renderRect.x2 < chopPoint)
      chopPoint = left.m_renderRect.x2 + min_space;
    left.m_renderRect.x2 = chopPoint - min_space;
    right.m_renderRect.x1 = chopPoint + min_space;
    return true;
  }
  return false;
}
