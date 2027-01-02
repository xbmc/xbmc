/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMObject.h"

#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CDRMConnector : public CDRMObject
{
public:
  explicit CDRMConnector(int fd, uint32_t connector);
  CDRMConnector(const CDRMConnector&) = delete;
  CDRMConnector& operator=(const CDRMConnector&) = delete;
  ~CDRMConnector() = default;

  std::string GetType();
  std::string GetStatus();
  std::string GetName();

  uint32_t GetEncoderId() const { return m_connector->encoder_id; }
  uint32_t* GetConnectorId() const { return &m_connector->connector_id; }
  int GetModesCount() const { return m_connector->count_modes; }
  drmModeModeInfoPtr GetModeForIndex(int index) const { return &m_connector->modes[index]; }

  bool IsConnected() { return m_connector->connection == DRM_MODE_CONNECTED; }
  bool CheckConnector();

  std::vector<uint8_t> GetEDID() const;

  //! What the HDMI Forum block of the EDID tells about the sink, all zero without that block
  struct HdmiForumInfo
  {
    //! Max_FRL_Rate, 0 if it does no FRL. 1 is 3 Gbit/s x 3 lanes, 2 is 6x3, 3 is 6x4, 4 is 8x4,
    //! 5 is 10x4 and 6 is 12x4
    int maxFrlRate{0};
    //! It takes YCbCr 4:2:0 above 8 bit (DC_30bit_420, DC_36bit_420 or DC_48bit_420)
    bool deepColor420{false};
  };
  HdmiForumInfo GetHdmiForumInfo() const;

  //! True if the connector has a mode with a pixel clock above the given one, in kHz
  bool HasModeAboveClock(uint32_t clockKHz) const;

private:
  struct DrmModeConnectorDeleter
  {
    void operator()(drmModeConnector* p) { drmModeFreeConnector(p); }
  };

  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> m_connector;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
