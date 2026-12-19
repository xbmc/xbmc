/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/WebPlayer/IWebHost.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"
#include "utils/Geometry.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct kodi_web_video_frame;

namespace KODI
{
namespace WEB
{

/*!
 * \brief The connection of one of the web client's video sinks
 */
class CWebVideoConnection
{
public:
  explicit CWebVideoConnection(int fd);
  ~CWebVideoConnection();

  int GetFd() const { return m_fd; }

  /*!
   * \brief Tell the sink Kodi no longer shows its frame; any thread
   */
  void Release(uint32_t id);

  /*!
   * \brief Tell the sink Kodi shows none of its frames any more
   */
  void Decline();

  /*!
   * \brief Where on the view the sink's video shows; empty until it tells
   */
  const CRect& GetRect() const { return m_rect; }
  void SetRect(const CRect& rect) { m_rect = rect; }

  /*!
   * \brief Whether the sink was offered no format as another sink held the
   * display plane; such a sink never holds it
   */
  bool IsRefused() const { return m_refused; }
  void Refuse() { m_refused = true; }

private:
  int m_fd;
  CRect m_rect;
  bool m_refused{false};
};

/*!
 * \brief A frame a video sink handed over; Kodi scans it out from the sink's
 * memory, and the sink gets it back once the frame returns to its pool
 */
class CWebVideoFrame : public CVideoBufferDRMPRIME
{
public:
  explicit CWebVideoFrame(int id);
  ~CWebVideoFrame() override;

  void Set(std::shared_ptr<CWebVideoConnection> connection,
           const kodi_web_video_frame& frame,
           const std::vector<int>& fds);
  void Clear();

  uint32_t GetWidth() const override { return m_width; }
  uint32_t GetHeight() const override { return m_height; }
  AVDRMFrameDescriptor* GetDescriptor() const override;

  uint32_t GetParN() const { return m_parN; }
  uint32_t GetParD() const { return m_parD; }
  uint32_t GetMatrix() const { return m_matrix; }
  uint32_t GetRange() const { return m_range; }
  uint32_t GetTransfer() const { return m_transfer; }

private:
  std::shared_ptr<CWebVideoConnection> m_connection;
  uint32_t m_frameId{0};
  uint32_t m_width{0};
  uint32_t m_height{0};
  uint32_t m_parN{1};
  uint32_t m_parD{1};
  uint32_t m_matrix{0};
  uint32_t m_range{0};
  uint32_t m_transfer{0};
  AVDRMFrameDescriptor m_descriptor{};
};

class CWebVideoFramePool : public IVideoBufferPool
{
public:
  ~CWebVideoFramePool() override;

  // implementation of IVideoBufferPool
  CVideoBuffer* Get() override;
  void Return(int id) override;

private:
  CCriticalSection m_critSection;
  std::vector<CWebVideoFrame*> m_all;
  std::deque<int> m_free;
};

/*!
 * \brief Serves the socket the web client's video sinks connect to, so the
 * video of web pages is shown on a display plane underneath the page. The
 * first sink to say hello holds the plane until its connection closes; a sink
 * that says hello meanwhile is offered no format and none of its frames is
 * shown
 */
class CWebVideoServer : private CThread
{
public:
  CWebVideoServer();
  ~CWebVideoServer() override;

  /*!
   * \brief Serve the sinks at path; dmaHeap names, when a sink connects, the node in
   * /dev/dma_heap whose buffers the display shows, or none
   */
  bool Start(const std::string& path,
             std::vector<std::pair<uint32_t, uint64_t>> formats,
             std::function<std::string()> dmaHeap);
  void Stop();
  const std::string& GetPath() const { return m_path; }

  /*!
   * \brief Send the frames to the observer, none with nullptr; any thread
   */
  void SetObserver(IWebVideoObserver* observer);

  /*!
   * \brief Show no frame of any sink from now on: the sinks are told, the
   * observer's video is cleared and a sink that connects later is offered no
   * format; any thread
   */
  void Decline();
  bool HasDeclined() const { return m_declined; }

private:
  void Process() override;
  void OnDeclined();
  void Accept();
  bool Receive(const std::shared_ptr<CWebVideoConnection>& connection);
  bool Hello(const std::shared_ptr<CWebVideoConnection>& connection);
  void Deliver(const std::shared_ptr<CWebVideoConnection>& connection,
               const kodi_web_video_frame& frame,
               const std::vector<int>& fds);
  void Clear();
  void Place(const CRect& rect);

  std::string m_path;
  int m_listenFd{-1};
  int m_stopFd{-1};
  int m_declineFd{-1};
  std::atomic<bool> m_declined{false};
  std::vector<std::pair<uint32_t, uint64_t>> m_formats;
  std::function<std::string()> m_dmaHeap;
  std::shared_ptr<CWebVideoFramePool> m_pool;
  std::vector<std::shared_ptr<CWebVideoConnection>> m_connections;
  std::shared_ptr<CWebVideoConnection> m_shownBy;
  std::shared_ptr<CWebVideoConnection> m_holder;
  CCriticalSection m_observerLock;
  IWebVideoObserver* m_observer{nullptr};
};

} // namespace WEB
} // namespace KODI
