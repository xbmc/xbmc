/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebTextFocus.h"

#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "web/WebInputLimits.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

using namespace KODI::WEB;

namespace
{
constexpr std::string_view REPORT_UNFOCUSED = "kodi-text-focus:0";

// The focus is reported again on every change of the document while a field has it, as a field
// that goes away or stops taking text sends no focus event on every engine.
constexpr const char* REPORT_SCRIPT = R"JS((function (prompt, marker, stringify, maxText) {
  var textTypes = ['text', 'search', 'email', 'url', 'tel', 'password', 'number'];
  var reported = 'kodi-text-focus:0';
  var observing = false;
  var observer = new MutationObserver(function () { update(false); });
  function active() {
    var element = document.activeElement;
    while (element && element.shadowRoot && element.shadowRoot.activeElement)
      element = element.shadowRoot.activeElement;
    return element;
  }
  function takesText(element) {
    if (!element)
      return false;
    if (element.isContentEditable || element instanceof HTMLTextAreaElement)
      return true;
    return element instanceof HTMLInputElement && textTypes.indexOf(element.type) >= 0;
  }
  function typeOf(element) {
    if (element instanceof HTMLInputElement)
      return element.type;
    return element instanceof HTMLTextAreaElement ? 'textarea' : 'editable';
  }
  function enterKeyOf(element) {
    var hint = element.getAttribute('enterkeyhint');
    if (hint) {
      hint = hint.toLowerCase().trim();
      if (hint === 'enter' || hint === 'done' || hint === 'go' || hint === 'next' ||
          hint === 'previous' || hint === 'search' || hint === 'send')
        return hint;
    }
    if (element instanceof HTMLTextAreaElement || element.isContentEditable)
      return 'done';
    if (element instanceof HTMLInputElement) {
      var form = element.form;
      if (form) {
        var elements = form.elements;
        var from = -1;
        for (var i = 0; i < elements.length; ++i)
          if (elements[i] === element)
            from = i;
        for (var j = from + 1; j < elements.length; ++j) {
          var next = elements[j];
          if (next instanceof HTMLInputElement && textTypes.indexOf(next.type) >= 0 &&
              !next.disabled && !next.readOnly)
            return 'next';
        }
      }
      if (element.type === 'search')
        return 'search';
    }
    return 'go';
  }
  function reachable() {
    for (var frame = window; frame !== frame.parent; frame = frame.parent) {
      try {
        if (!frame.parent.document)
          return false;
      } catch (e) {
        return false;
      }
    }
    return true;
  }
  function describe(element, activated) {
    var type = typeOf(element);
    var hidden = type === 'password';
    var text = hidden ? '' : (type === 'editable' ? element.innerText : element.value);
    var field = {type: type,
                 text: text,
                 hidden: hidden,
                 editable: !element.readOnly && !element.disabled && element.inputMode !== 'none',
                 reachable: reachable(),
                 activated: activated,
                 enterKey: enterKeyOf(element)};
    if (typeof text === 'string' && text.length > maxText) {
      field.text = '';
      field.textSize = text.length;
      field.editable = false;
    }
    return field;
  }
  function report(body) {
    if (body === reported)
      return;
    reported = body;
    prompt(marker, body);
  }
  function update(activated) {
    var element = active();
    var focused = takesText(element);
    if (focused !== observing) {
      observing = focused;
      if (focused)
        observer.observe(document, {childList: true, subtree: true, attributes: true,
                                    attributeFilter: ['type', 'contenteditable', 'disabled',
                                                      'readonly', 'inputmode', 'enterkeyhint']});
      else
        observer.disconnect();
    }
    if (!focused) {
      report('kodi-text-focus:0');
      return;
    }
    if (activated)
      reported = '';
    report('kodi-text-focus:1' + stringify(describe(element, activated)));
  }
  function tapped(event) {
    var element = active();
    if (event.isTrusted && takesText(element) && event.composedPath().indexOf(element) >= 0)
      update(true);
  }
  function changed() {
    update(false);
  }
  document.addEventListener('focusin', changed, true);
  document.addEventListener('focusout', changed, true);
  document.addEventListener('input', changed, true);
  document.addEventListener('click', tapped, true);
})(window.prompt.bind(window), )JS";

constexpr const char* FOCUSED_FIELD = R"JS(
  function focusedField() {
    var frames = [];
    var element = document.activeElement;
    for (;;) {
      while (element && element.shadowRoot && element.shadowRoot.activeElement)
        element = element.shadowRoot.activeElement;
      if (!element || (element.localName !== 'iframe' && element.localName !== 'frame'))
        return element ? {element: element, frames: frames} : null;
      var inner = null;
      try {
        inner = element.contentDocument;
      } catch (e) {
      }
      if (!inner)
        return null;
      frames.push(element);
      element = inner.activeElement;
    }
  }
)JS";

// The native setter is called where the engine refuses the edit, as frameworks such as React
// redefine value on the element itself.
constexpr const char* ENTRY_SCRIPT = R"JS(
  var found = focusedField();
  if (!found)
    return;
  var element = found.element;
  var doc = element.ownerDocument;
  var view = doc.defaultView;
  var input = element instanceof view.HTMLInputElement;
  var textArea = element instanceof view.HTMLTextAreaElement;
  if (input || textArea) {
    element.select();
  } else if (element.isContentEditable) {
    var range = doc.createRange();
    range.selectNodeContents(element);
    var selection = doc.getSelection();
    selection.removeAllRanges();
    selection.addRange(range);
  } else {
    return;
  }
  if (doc.execCommand(text ? 'insertText' : 'delete', false, text))
    return;
  if (input || textArea) {
    var prototype = input ? view.HTMLInputElement.prototype : view.HTMLTextAreaElement.prototype;
    Object.getOwnPropertyDescriptor(prototype, 'value').set.call(element, text);
  } else {
    element.textContent = text;
  }
  element.dispatchEvent(new view.InputEvent('input', {bubbles: true, data: text,
                                                      inputType: 'insertReplacementText'}));
)JS";

constexpr const char* STEP_SCRIPT = R"JS(
  var found = focusedField();
  if (!found)
    return;
  var element = found.element;
  var view = element.ownerDocument.defaultView;
  var textTypes = ['text', 'search', 'email', 'url', 'tel', 'password', 'number'];
  var candidates = element.form ? element.form.elements
                                : element.ownerDocument.querySelectorAll('input, textarea');
  function takesText(candidate) {
    var takes = (candidate instanceof view.HTMLTextAreaElement ||
                 (candidate instanceof view.HTMLInputElement &&
                  textTypes.indexOf(candidate.type) >= 0));
    return takes && !candidate.disabled && !candidate.readOnly &&
           candidate.getClientRects().length > 0;
  }
  var index = -1;
  for (var i = 0; i < candidates.length; ++i)
    if (candidates[i] === element)
      index = i;
  if (forward) {
    for (var j = index + 1; j < candidates.length; ++j)
      if (takesText(candidates[j])) {
        candidates[j].focus();
        return;
      }
  } else {
    for (var k = index - 1; k >= 0; --k)
      if (takesText(candidates[k])) {
        candidates[k].focus();
        return;
      }
  }
)JS";

constexpr const char* ABOVE_SCRIPT = R"JS(
  function up(node) {
    if (node.parentElement)
      return node.parentElement;
    var root = node.getRootNode();
    return root && root.host ? root.host : null;
  }
  function scroll(box, by, styled) {
    if (styled) {
      var overflow = box.ownerDocument.defaultView.getComputedStyle(box).overflowY;
      if (overflow !== 'auto' && overflow !== 'scroll')
        return 0;
    }
    var before = box.scrollTop;
    box.scrollTop = before + by;
    return box.scrollTop - before;
  }
  var found = focusedField();
  if (!found || !found.element.getBoundingClientRect)
    return;
  var rect = found.element.getBoundingClientRect();
  var bottom = rect.bottom;
  for (var i = 0; i < found.frames.length; ++i)
    bottom += found.frames[i].getBoundingClientRect().top + found.frames[i].clientTop;
  var excess = bottom + rect.height - covered * window.innerHeight;
  var node = found.element;
  for (var level = found.frames.length; excess > 0; --level) {
    for (var box = up(node); box && excess > 0; box = up(box))
      excess -= scroll(box, excess, true);
    if (excess > 0 && node.ownerDocument.scrollingElement)
      excess -= scroll(node.ownerDocument.scrollingElement, excess, false);
    if (level === 0)
      break;
    node = found.frames[level - 1];
  }
)JS";

std::string Quoted(const std::string& text)
{
  std::string quoted;
  CJSONVariantWriter::Write(CVariant{text}, quoted, true);
  return quoted;
}

bool BoolOf(const CVariant& report, const char* name)
{
  return report[name].isBoolean() && report[name].asBoolean();
}

WebEnterKey EnterKeyOf(const CVariant& report)
{
  if (!report["enterKey"].isString())
    return WebEnterKey::DONE;
  const std::string keyword = report["enterKey"].asString();
  if (keyword == "enter")
    return WebEnterKey::ENTER;
  if (keyword == "done")
    return WebEnterKey::DONE;
  if (keyword == "go")
    return WebEnterKey::GO;
  if (keyword == "next")
    return WebEnterKey::NEXT;
  if (keyword == "previous")
    return WebEnterKey::PREVIOUS;
  if (keyword == "search")
    return WebEnterKey::SEARCH;
  if (keyword == "send")
    return WebEnterKey::SEND;
  return WebEnterKey::DONE;
}
} // namespace

std::string KODI::WEB::TextFocusReportScript(const std::string& prompt)
{
  return REPORT_SCRIPT + Quoted(prompt) + ", JSON.stringify.bind(JSON), " +
         std::to_string(MAX_TEXT_FIELD_BYTES) + ");\n";
}

bool KODI::WEB::ParseTextFocusReport(std::string_view body,
                                     std::optional<WebTextField>& field,
                                     std::optional<size_t>* refusedSize)
{
  if (refusedSize)
    refusedSize->reset();
  if (body.size() > MAX_PAGE_REQUEST_BYTES)
    return false;
  if (body == REPORT_UNFOCUSED)
  {
    field.reset();
    return true;
  }
  if (!body.starts_with(REPORT_FOCUSED))
    return false;

  CVariant report;
  if (!CJSONVariantParser::Parse(std::string(body.substr(REPORT_FOCUSED.size())), report,
                                 MAX_TEXT_FOCUS_REPORT_DEPTH) ||
      !report.isObject() || !report["type"].isString())
    return false;

  WebTextField reported;
  reported.type = report["type"].asString();
  reported.hidden = BoolOf(report, "hidden");
  reported.editable = BoolOf(report, "editable");
  if (!reported.hidden && report["text"].isString())
  {
    std::string text = report["text"].asString();
    const CVariant& textSize = report["textSize"];
    if (text.empty() &&
        (textSize.isUnsignedInteger() ||
         (textSize.isSignedInteger() && textSize.asInteger() > 0)) &&
        textSize.asUnsignedInteger() > MAX_TEXT_FIELD_BYTES)
    {
      if (refusedSize)
        *refusedSize = static_cast<size_t>(
            std::min<uint64_t>(textSize.asUnsignedInteger(), std::numeric_limits<size_t>::max()));
      reported.editable = false;
    }
    else if (text.size() > MAX_TEXT_FIELD_BYTES)
    {
      if (refusedSize)
        *refusedSize = text.size();
      reported.editable = false;
    }
    else
      reported.text = std::move(text);
  }
  reported.reachable = BoolOf(report, "reachable");
  reported.activated = BoolOf(report, "activated");
  reported.enterKey = EnterKeyOf(report);
  field = std::move(reported);
  return true;
}

std::string KODI::WEB::TextEntryScript(const std::string& text)
{
  return std::string("(function (text) {") + FOCUSED_FIELD + ENTRY_SCRIPT + "})(" + Quoted(text) +
         ");\n";
}

std::string KODI::WEB::TextFieldStepScript(bool forward)
{
  return std::string("(function (forward) {") + FOCUSED_FIELD + STEP_SCRIPT + "})(" +
         (forward ? "true" : "false") + ");\n";
}

std::string KODI::WEB::TextFieldAboveScript(float coveredTop)
{
  return std::string("(function (covered) {") + FOCUSED_FIELD + ABOVE_SCRIPT + "})(" +
         StringUtils::Format("{}", coveredTop) + ");\n";
}
