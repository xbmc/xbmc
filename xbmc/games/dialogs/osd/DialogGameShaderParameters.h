/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/RetroPlayer/shaders/ShaderTypes.h"
#include "settings/dialogs/GUIDialogSettingsManualBase.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace KODI::GAME
{
/*!
 * \ingroup games
 *
 * \brief Adjusts the parameters of the game's video filter while it plays
 */
class CDialogGameShaderParameters : public CGUIDialogSettingsManualBase
{
public:
  CDialogGameShaderParameters();
  ~CDialogGameShaderParameters() override;

  /*!
   * \brief Read the parameters a shader preset declares
   *
   * \return The parameters in the order the preset declares them, each with
   *         the value the preset gives it, empty if there are none to adjust, or
   *         nothing if the preset can't be read
   */
  static std::optional<std::vector<SHADER::ShaderParameter>> GetParameters(
      const std::string& presetPath);

  /*!
   * \brief Set the video filter to adjust, before the dialog opens
   *
   * \param name The filter's name
   * \param presetPath The filter's shader preset, which the game uses
   * \param parameters The preset's parameters, from GetParameters()
   */
  void SetVideoFilter(std::string name,
                      std::string presetPath,
                      std::vector<SHADER::ShaderParameter> parameters);

  /*!
   * \brief The adjusted copy that saving made of a filter that wasn't the
   * player's own, which the game now uses, or empty if there's none
   */
  const std::string& GetCopyPresetPath() const { return m_copyPresetPath; }

  // Implementation of CGUIControl
  bool OnMessage(CGUIMessage& message) override;

  // Implementation of CGUIWindow
  bool CanBeActivated() const override { return false; } // It needs a video filter

protected:
  // Implementation of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  // Specialization of CGUIDialogSettingsBase
  bool AllowResettingSettings() const override { return false; }
  bool Save() override { return true; }
  void SetupView() override;
  std::string GetLocalizedString(uint32_t labelId) const override;

  // Specialization of CGUIDialogSettingsManualBase
  void InitializeSettings() override;

private:
  /*!
   * \brief Every parameter's value, as the game shows it
   */
  SHADER::ShaderParameterMap GetValues() const;

  /*!
   * \brief Save the values over the filter
   *
   * A filter that isn't one the player saved is saved as an adjusted copy,
   * which the game then uses.
   */
  void SaveValues();

  /*!
   * \brief Put every parameter back to the filter's own value
   */
  void ResetValues();

  std::string m_name;
  std::string m_presetPath;
  std::vector<SHADER::ShaderParameter> m_parameters;
  std::string m_copyPresetPath;
};
} // namespace KODI::GAME
