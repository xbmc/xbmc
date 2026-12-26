/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "windowing/PageLayer.h"

//! The DMA-BUF planes of a page buffer as a DRM PRIME picture, which texture imports and display
//! planes take
class CPageBufferDRMPRIME : public CVideoBufferDRMPRIME
{
public:
  CPageBufferDRMPRIME() : CVideoBufferDRMPRIME(0) {}

  void Set(const KODI::WINDOWING::PageBuffer& buffer)
  {
    m_descriptor = {};
    m_width = buffer.width;
    m_height = buffer.height;

    AVDRMLayerDescriptor& layer = m_descriptor.layers[0];
    m_descriptor.nb_layers = 1;
    layer.format = buffer.fourcc;
    layer.nb_planes = static_cast<int>(buffer.planeCount);
    for (unsigned int i = 0; i < buffer.planeCount; ++i)
    {
      const KODI::WINDOWING::PageBufferPlane& plane = buffer.planes[i];
      int object = 0;
      while (object < m_descriptor.nb_objects && m_descriptor.objects[object].fd != plane.fd)
        ++object;
      if (object == m_descriptor.nb_objects)
      {
        m_descriptor.objects[object].fd = plane.fd;
        m_descriptor.objects[object].format_modifier = buffer.modifier;
        ++m_descriptor.nb_objects;
      }
      layer.planes[i].object_index = object;
      layer.planes[i].offset = plane.offset;
      layer.planes[i].pitch = plane.pitch;
    }
  }

  uint32_t GetWidth() const override { return m_width; }
  uint32_t GetHeight() const override { return m_height; }
  AVDRMFrameDescriptor* GetDescriptor() const override
  {
    return const_cast<AVDRMFrameDescriptor*>(&m_descriptor);
  }

private:
  AVDRMFrameDescriptor m_descriptor{};
  uint32_t m_width{0};
  uint32_t m_height{0};
};
