/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/RetroPlayer/shaders/ShaderTypes.h"

#include <string>
#include <vector>

namespace KODI::GAME
{
/*!
 * \ingroup games
 *
 * \brief A video filter in the list the game's video filter dialog shows
 */
struct VideoFilterEntry
{
  std::string path; //!< Relative to the shader add-on's presets, or a full path
  std::string name;
  std::string category;
};

/*!
 * \ingroup games
 *
 * \brief The video filters the game's video filter dialog offers
 *
 * The list is the shader add-on's own, or the player's copy of it in the
 * add-on's user data, which add-on updates leave alone. Changes are saved to
 * the copy, so the first change makes it.
 */
class CVideoFilterList
{
public:
  /*!
   * \brief Read the player's copy of the list, or the add-on's list if there's
   * no copy or it can't be read
   *
   * \return False if the add-on has no list file, or neither list can be read
   */
  bool Load();

  /*!
   * \brief Write the list to the player's copy
   */
  bool Save();

  std::vector<VideoFilterEntry>& GetEntries() { return m_entries; }
  const std::vector<VideoFilterEntry>& GetEntries() const { return m_entries; }

  /*!
   * \brief The path the entry's preset is read from
   */
  std::string GetPresetPath(const VideoFilterEntry& entry) const;

  /*!
   * \brief The path the list keeps for a preset, relative if it's one of the
   * add-on's
   */
  std::string GetListPath(const std::string& presetPath) const;

  /*!
   * \brief The folder of the add-on's presets, which relative paths start from
   */
  const std::string& GetPresetsFolder() const { return m_presetsFolder; }

  /*!
   * \brief True if the preset is one saved from another filter, which can be
   * saved over and is deleted with the last filter that uses it
   */
  static bool IsSavedPreset(const std::string& presetPath);

  /*!
   * \brief Write a preset that takes another's passes and gives its parameters
   * these values
   *
   * A saved preset is given the preset its own was saved from, so saving one
   * again doesn't lengthen a chain of presets.
   *
   * \param presetPath The preset to write
   * \param basePresetPath The preset whose passes it takes
   * \param values Every parameter's value
   */
  static bool WritePreset(const std::string& presetPath,
                          const std::string& basePresetPath,
                          const SHADER::ShaderParameterMap& values);

  /*!
   * \brief Write a preset with the same passes and values as another
   *
   * \param presetPath The preset to write
   * \param sourcePresetPath The preset it copies
   */
  static bool CopyPreset(const std::string& presetPath, const std::string& sourcePresetPath);

  /*!
   * \brief A new path in the saved presets' folder for a filter of this name
   *
   * \param name The filter's name
   * \param basePresetPath The preset it's saved from, whose type it keeps
   */
  static std::string MakePresetPath(const std::string& name, const std::string& basePresetPath);

  /*!
   * \brief The path a preset is read from, given its path in a list and the
   * folder relative paths start from
   */
  static std::string ResolvePath(const std::string& listPath, const std::string& presetsFolder);

  /*!
   * \brief The path a list keeps for a preset, given the folder relative paths
   * start from
   */
  static std::string MakeListPath(const std::string& presetPath, const std::string& presetsFolder);

private:
  std::string m_presetsFolder;
  bool m_userListDamaged{false};
  std::vector<VideoFilterEntry> m_entries;
};
} // namespace KODI::GAME
