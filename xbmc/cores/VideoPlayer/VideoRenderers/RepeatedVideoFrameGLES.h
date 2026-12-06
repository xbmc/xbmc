/*
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_gl.h"

#if HAS_GLES >= 3

#include <array>
#include <cstdint>
#include <optional>

class CRepeatedVideoFrameGLES
{
public:
  using Rect = std::array<GLint, 4>;

  struct Target
  {
    Rect rect;
    GLenum format;
    bool scissor;
  };

  ~CRepeatedVideoFrameGLES() { Clear(); }

  bool Observe(uint64_t picture)
  {
    if (picture == m_picture)
    {
      const bool held = m_repeated;
      m_repeated = true;
      return m_repeatCadence || held;
    }

    // Wait for a pattern before saving output. Isolated repeats would make
    // both the copy and the following picture's copy unnecessary.
    m_repeatCadence = m_repeated && m_previousRepeated;
    m_previousRepeated = m_repeated;
    m_repeated = false;
    m_picture = picture;
    Invalidate();
    return m_repeatCadence;
  }

  void Invalidate() { m_ready = false; }

  void Clear()
  {
    if (m_framebuffer)
      glDeleteFramebuffers(1, &m_framebuffer);
    if (m_color)
      glDeleteRenderbuffers(1, &m_color);
    m_framebuffer = m_color = 0;
    m_format = 0;
    m_picture = 0;
    m_ready = m_repeated = m_previousRepeated = m_repeatCadence = m_failed = false;
  }

  std::optional<Target> GetTarget(const Rect& rect) const
  {
    if (m_failed)
      return std::nullopt;

    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor)
    {
      GLint box[4];
      glGetIntegerv(GL_SCISSOR_BOX, box);
      if (rect[0] < box[0] || rect[1] < box[1] || rect[2] > box[0] + box[2] ||
          rect[3] > box[1] + box[3])
        return std::nullopt;
    }

    const GLenum format = DefaultFormat();
    if (!format)
      return std::nullopt;
    return Target{rect, format, scissor};
  }

  bool Restore(const Target& target)
  {
    const auto& rect = target.rect;
    if (!m_ready || rect != m_rect || target.format != m_format)
      return false;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_framebuffer);
    glBlitFramebuffer(0, 0, m_width, m_height, rect[0], rect[1], rect[2], rect[3],
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    return FinishCopy();
  }

  bool Store(const Target& target)
  {
    Invalidate();
    const auto& rect = target.rect;
    const GLsizei width = rect[2] - rect[0], height = rect[3] - rect[1];
    if (m_failed || !Allocate(target.format, width, height))
    {
      m_failed = true;
      return false;
    }

    // The destination is local to the cache, not to the window's scissor box.
    if (target.scissor)
      glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
    glBlitFramebuffer(rect[0], rect[1], rect[2], rect[3], 0, 0, width, height, GL_COLOR_BUFFER_BIT,
                      GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    if (target.scissor)
      glEnable(GL_SCISSOR_TEST);
    m_rect = rect;
    return FinishCopy();
  }

private:
  bool FinishCopy()
  {
    m_ready = glGetError() == GL_NO_ERROR;
    m_failed = !m_ready;
    return m_ready;
  }

  static GLenum DefaultFormat()
  {
    GLint read, draw, samples;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_SAMPLES, &samples);
    if (read || draw || samples)
      return 0;

    const auto get = [](GLenum name)
    {
      GLint result = 0;
      glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_BACK, name, &result);
      return result;
    };
    if (get(GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING) != GL_LINEAR ||
        get(GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE) != GL_UNSIGNED_NORMALIZED)
      return 0;

    const GLint red = get(GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE);
    const GLint green = get(GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE);
    const GLint blue = get(GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE);
    const GLint alpha = get(GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE);
    if (red == 8 && green == 8 && blue == 8 && (alpha == 0 || alpha == 8))
      return GL_RGBA8;
    if (red == 10 && green == 10 && blue == 10 && (alpha == 0 || alpha == 2))
      return GL_RGB10_A2;
    return 0;
  }

  bool Allocate(GLenum format, GLsizei width, GLsizei height)
  {
    if (m_format == format && m_width == width && m_height == height)
      return true;

    m_format = 0;
    if (!m_framebuffer)
      glGenFramebuffers(1, &m_framebuffer);
    if (!m_color)
      glGenRenderbuffers(1, &m_color);
    if (!m_framebuffer || !m_color)
      return false;

    GLint renderbuffer;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, m_color);
    glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
    glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
    glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_color);
    const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    if (glGetError() != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE)
      return false;

    m_format = format;
    m_width = width;
    m_height = height;
    return true;
  }

  Rect m_rect{};
  GLuint m_framebuffer{0};
  GLuint m_color{0};
  GLenum m_format{0};
  GLsizei m_width{0};
  GLsizei m_height{0};
  uint64_t m_picture{0};
  bool m_ready{false};
  bool m_repeated{false};
  bool m_previousRepeated{false};
  bool m_repeatCadence{false};
  bool m_failed{false};
};

#endif
