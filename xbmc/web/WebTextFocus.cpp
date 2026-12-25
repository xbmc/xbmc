/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebTextFocus.h"

#include "utils/JSONVariantWriter.h"
#include "utils/Variant.h"

using namespace KODI::WEB;

namespace
{
constexpr std::string_view REPORT_FOCUSED = "kodi-text-focus:1";
constexpr std::string_view REPORT_UNFOCUSED = "kodi-text-focus:0";

// The focus is reported again on every change of the document while a field has it, as a field
// that goes away or stops taking text sends no focus event on every engine.
constexpr const char* REPORT_SCRIPT = R"JS((function (prompt, marker) {
  var textTypes = ['text', 'search', 'email', 'url', 'tel', 'password', 'number'];
  var focused = false;
  var observer = new MutationObserver(update);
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
  function update() {
    var now = takesText(active());
    if (now === focused)
      return;
    focused = now;
    if (focused)
      observer.observe(document, {childList: true, subtree: true, attributes: true,
                                  attributeFilter: ['type', 'contenteditable', 'disabled']});
    else
      observer.disconnect();
    prompt(marker, 'kodi-text-focus:' + (focused ? '1' : '0'));
  }
  document.addEventListener('focusin', update, true);
  document.addEventListener('focusout', update, true);
})(window.prompt.bind(window), )JS";
} // namespace

std::string KODI::WEB::TextFocusReportScript(const std::string& prompt)
{
  std::string quoted;
  CJSONVariantWriter::Write(CVariant{prompt}, quoted, true);
  return REPORT_SCRIPT + quoted + ");\n";
}

std::optional<bool> KODI::WEB::ParseTextFocusReport(std::string_view body)
{
  if (body == REPORT_FOCUSED)
    return true;
  if (body == REPORT_UNFOCUSED)
    return false;
  return {};
}
