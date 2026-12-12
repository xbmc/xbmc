/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <string>

struct SubtitleStreamInfo;

/*!
 * \brief Subtitle files drawn by Kodi over video that the system renders
 */
class CAVPlayerSubtitles
{
public:
  CAVPlayerSubtitles();
  ~CAVPlayerSubtitles();

  /*!
   * \brief Make a subtitle file selectable
   * \param videoPath path of the playing item, used to name the subtitle
   * \return index of the file
   */
  int Add(const std::string& videoPath, const std::string& path);
  int Count() const;
  void GetInfo(int index, SubtitleStreamInfo& info) const;

  /*!
   * \param index file to show, or -1 for none
   */
  void Select(int index);
  int Selected() const;

  /*!
   * \brief Show what Cue() is given, in place of a file
   */
  void SelectCues();

  /*!
   * \brief Replace the text shown from a play time on
   * \param text the text with ASS override tags, empty for none
   */
  void Cue(double seconds, const std::string& text);
  void FlushCues();

  void SetDelay(float seconds);
  float GetDelay() const;
  void SetVerticalPosition(int value, bool save);

  /*!
   * \brief Draw the selected file's cues for a play time. Render thread only.
   */
  void Render(double seconds, float videoWidth, float videoHeight);

  /*!
   * \brief Forget all files. Render thread only.
   */
  void Clear();

private:
  struct State;
  struct Renderer;
  std::shared_ptr<State> m_state;
  std::unique_ptr<Renderer> m_renderer;
};
