/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DialogGameShaderParameters.h"

#include "ServiceBroker.h"
#include "cores/RetroPlayer/shaders/IShaderPreset.h"
#include "cores/RetroPlayer/shaders/ShaderPresetFactory.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "games/GameServices.h"
#include "games/dialogs/osd/VideoFilterList.h"
#include "guilib/GUIMacros.h"
#include "guilib/GUIMessage.h"
#include "guilib/WindowIDs.h"
#include "settings/GameSettings.h"
#include "settings/MediaSettings.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingSection.h"
#include "settings/lib/SettingsManager.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <string_view>
#include <utility>

using namespace KODI;
using namespace GAME;

namespace
{
constexpr std::string_view SETTING_PARAMETER_PREFIX = "gameshaderparameters.parameter.";

// The dialog's side buttons
constexpr int CONTROL_SAVE = CONTROL_SETTINGS_OKAY_BUTTON;
constexpr int CONTROL_CLOSE = CONTROL_SETTINGS_CANCEL_BUTTON;
constexpr int CONTROL_RESET = CONTROL_SETTINGS_CUSTOM_BUTTON;

// Labels for the text the shaders give their parameters, beyond Kodi's own strings
constexpr uint32_t PARAMETER_LABEL_BASE = 900000;

// Receives the passes a preset loader reads
class CPresetPasses : public SHADER::IShaderPreset
{
public:
  bool ReadPresetFile(const std::string& presetPath) override { return false; }
  bool RenderUpdate(SHADER::IShaderTexture& sourceTexture,
                    SHADER::IShaderTexture& targetTexture) override
  {
    return false;
  }
  void SetSpeed(double speed) override {}
  void SetVideoSize(unsigned int videoWidth, unsigned int videoHeight) override {}
  bool SetShaderPreset(const std::string& shaderPresetPath) override { return false; }
  const std::string& GetShaderPreset() const override { return m_presetPath; }
  std::vector<SHADER::ShaderPass>& GetPasses() override { return m_passes; }
  void ReleaseTextures() override {}
  void SetParameterValues(const SHADER::ShaderParameterMap& values) override {}

private:
  std::string m_presetPath;
  std::vector<SHADER::ShaderPass> m_passes;
};

// The decimals a value needs, up to six
size_t GetDecimals(float value)
{
  const std::string text = StringUtils::Format("{:.6f}", value);
  const size_t last = text.find_last_not_of('0');
  return last - text.find('.');
}

std::string GetFormatString(float step, float value)
{
  return "{:." + std::to_string(std::max(GetDecimals(step), GetDecimals(value))) + "f}";
}

// A parameter with no range heads the ones after it
bool IsHeading(const SHADER::ShaderParameter& parameter)
{
  return parameter.maximum <= parameter.minimum;
}
} // namespace

CDialogGameShaderParameters::CDialogGameShaderParameters()
  : CGUIDialogSettingsManualBase(WINDOW_DIALOG_GAME_SHADER_PARAMETERS, "DialogSettings.xml")
{
}

CDialogGameShaderParameters::~CDialogGameShaderParameters() = default;

std::optional<std::vector<SHADER::ShaderParameter>> CDialogGameShaderParameters::GetParameters(
    const std::string& presetPath)
{
  CPresetPasses preset;
  if (!CServiceBroker::GetGameServices().VideoShaders().LoadPreset(presetPath, preset))
    return {};

  std::vector<SHADER::ShaderParameter> parameters;

  // Each pass is given every parameter of the preset
  for (const SHADER::ShaderPass& pass : preset.GetPasses())
  {
    for (const SHADER::ShaderParameter& parameter : pass.parameters)
    {
      if (std::ranges::none_of(parameters, [&parameter](const SHADER::ShaderParameter& known)
                               { return known.strId == parameter.strId; }))
        parameters.emplace_back(parameter);
    }
  }

  if (std::ranges::all_of(parameters, IsHeading))
    parameters.clear();

  return parameters;
}

void CDialogGameShaderParameters::SetVideoFilter(std::string name,
                                                 std::string presetPath,
                                                 std::vector<SHADER::ShaderParameter> parameters)
{
  m_name = std::move(name);
  m_presetPath = std::move(presetPath);
  m_parameters = std::move(parameters);
  m_copyPresetPath.clear();
}

bool CDialogGameShaderParameters::OnMessage(CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_CLICKED)
  {
    switch (message.GetSenderId())
    {
      case CONTROL_SAVE:
        SaveValues();
        return true;
      case CONTROL_RESET:
        ResetValues();
        return true;
      default:
        break;
    }
  }

  return CGUIDialogSettingsManualBase::OnMessage(message);
}

void CDialogGameShaderParameters::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  CGUIDialogSettingsManualBase::OnSettingChanged(setting);

  const std::string& settingId = setting->GetId();
  if (!settingId.starts_with(SETTING_PARAMETER_PREFIX))
    return;

  const unsigned int index =
      StringUtils::ToUint32(settingId.substr(SETTING_PARAMETER_PREFIX.size()), 0);
  if (index >= m_parameters.size())
    return;

  const SHADER::ShaderParameter& parameter = m_parameters[index];
  const auto value =
      static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());

  ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();

  auto values = gameSettings.ShaderParameters();
  if (value == parameter.current)
    values.erase(parameter.strId);
  else
    values[parameter.strId] = value;

  gameSettings.SetShaderParameters(std::move(values));
  gameSettings.NotifyObservers(ObservableMessageSettingsChanged);
}

void CDialogGameShaderParameters::SetupView()
{
  CGUIDialogSettingsManualBase::SetupView();

  SetHeading(m_name);
  SET_CONTROL_LABEL(CONTROL_SAVE, 190); // "Save"
  SET_CONTROL_LABEL(CONTROL_CLOSE, 15067); // "Close"
  SET_CONTROL_LABEL(CONTROL_RESET, 409); // "Defaults"
}

std::string CDialogGameShaderParameters::GetLocalizedString(uint32_t labelId) const
{
  if (labelId >= PARAMETER_LABEL_BASE && labelId - PARAMETER_LABEL_BASE < m_parameters.size())
  {
    size_t index = labelId - PARAMETER_LABEL_BASE;
    const SHADER::ShaderParameter& parameter = m_parameters[index];

    std::string label = parameter.description;
    StringUtils::Trim(label);
    if (!IsHeading(parameter))
      return label.empty() ? parameter.strId : label;

    // Headings in a row share the label of the parameters below them
    for (; index > 0 && IsHeading(m_parameters[index - 1]); --index)
    {
      std::string heading = m_parameters[index - 1].description;
      StringUtils::Trim(heading);
      if (!heading.empty())
        label = label.empty() ? heading : heading + " - " + label;
    }
    return label;
  }

  return CGUIDialogSettingsManualBase::GetLocalizedString(labelId);
}

void CDialogGameShaderParameters::InitializeSettings()
{
  CGUIDialogSettingsManualBase::InitializeSettings();

  const std::shared_ptr<CSettingCategory> category = AddCategory("gameshaderparameters", -1);
  if (!category)
  {
    CLog::LogF(LOGERROR, "Unable to set up the settings");
    return;
  }

  const auto& values = CMediaSettings::GetInstance().GetCurrentGameSettings().ShaderParameters();

  std::shared_ptr<CSettingGroup> group;
  for (unsigned int i = 0; i < m_parameters.size(); ++i)
  {
    const SHADER::ShaderParameter& parameter = m_parameters[i];
    const auto label = static_cast<int>(PARAMETER_LABEL_BASE + i);

    if (IsHeading(parameter))
    {
      group = AddGroup(category, label);
      continue;
    }

    if (!group)
      group = AddGroup(category);

    float step = parameter.step;
    if (step <= 0.0f)
      step = (parameter.maximum - parameter.minimum) / 100.0f;

    float value = parameter.current;
    if (const auto it = values.find(parameter.strId); it != values.end())
      value = it->second;

    AddSlider(group, std::string{SETTING_PARAMETER_PREFIX} + std::to_string(i), label,
              SettingLevel::Basic, value, GetFormatString(step, parameter.current),
              parameter.minimum, step, parameter.maximum);
  }
}

SHADER::ShaderParameterMap CDialogGameShaderParameters::GetValues() const
{
  const auto& gameValues =
      CMediaSettings::GetInstance().GetCurrentGameSettings().ShaderParameters();

  SHADER::ShaderParameterMap values;
  for (const SHADER::ShaderParameter& parameter : m_parameters)
  {
    if (IsHeading(parameter))
      continue;

    const auto it = gameValues.find(parameter.strId);
    values[parameter.strId] = it != gameValues.end() ? it->second : parameter.current;
  }

  return values;
}

void CDialogGameShaderParameters::SaveValues()
{
  std::string presetPath = m_presetPath;
  if (!CVideoFilterList::IsSavedPreset(m_presetPath))
    presetPath = CVideoFilterList::MakePresetPath(m_name, m_presetPath);

  const SHADER::ShaderParameterMap values = GetValues();
  if (!CVideoFilterList::WritePreset(presetPath, m_presetPath, values))
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, m_name,
                                          GetLocalizedString(35495)); // "Couldn't save the filter"
    return;
  }

  ::CGameSettings& gameSettings = CMediaSettings::GetInstance().GetCurrentGameSettings();

  // The preset holds the values now, and is read again
  for (SHADER::ShaderParameter& parameter : m_parameters)
  {
    if (const auto it = values.find(parameter.strId); it != values.end())
      parameter.current = it->second;
  }
  gameSettings.SetShaderParameters({});
  if (presetPath != m_presetPath)
  {
    m_copyPresetPath = presetPath;
    m_presetPath = presetPath;
    gameSettings.SetVideoFilter(presetPath);
  }
  else
  {
    gameSettings.ReloadVideoFilter();
  }
  gameSettings.NotifyObservers(ObservableMessageSettingsChanged);

  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, m_name,
                                        GetLocalizedString(35497)); // "Filter saved"
}

void CDialogGameShaderParameters::ResetValues()
{
  for (unsigned int i = 0; i < m_parameters.size(); ++i)
  {
    if (!IsHeading(m_parameters[i]))
      GetSettingsManager()->SetNumber(std::string{SETTING_PARAMETER_PREFIX} + std::to_string(i),
                                      static_cast<double>(m_parameters[i].current));
  }
}
