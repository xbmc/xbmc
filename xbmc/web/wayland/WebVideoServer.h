/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"
#include "utils/Geometry.h"
#include "web/WebTypes.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct kodi_web_video_frame;

namespace KODI::WEB
{

//! The frames of a page's video Kodi keeps while it waits for the next one: the frame on the video
//! plane, the frame it replaced until the plane has moved on, and a late frame the render manager
//! skipped
constexpr unsigned int VIDEO_FRAMES_HELD = 3;

/*!
 * \brief Receives the video the engine's sinks hand to Kodi, on the server's thread.
 */
class IWebVideoObserver
{
public:
  virtual ~IWebVideoObserver() = default;

  //! A frame is due; the observer takes over one reference to it.
  virtual void OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) = 0;

  //! The video has ended, as the sink of its last frame said so or closed, or Kodi declined it,
  //! and shows nothing until its next frame.
  virtual void OnWebVideoClear() = 0;

  //! Where on the view the video shows, in the view's pixels; an empty rectangle leaves the
  //! placement to Kodi.
  virtual void OnWebVideoRect(const CRect& rect) = 0;
};

/*!
 * \brief The connection of one of the engine's video sinks.
 */
class CWebVideoConnection
{
public:
  explicit CWebVideoConnection(int fd);
  ~CWebVideoConnection();

  int GetFd() const { return m_fd; }

  //! Tell the sink Kodi no longer shows its frame; any thread.
  void Release(uint32_t id);

  //! Tell the sink holding the plane that Kodi shows none of its frames until it accepts them.
  void Decline();

  //! Tell the sink holding the plane that Kodi shows its frames again.
  void Accept();

  //! Where on the view the sink's video shows; empty until it tells.
  const CRect& GetRect() const { return m_rect; }
  void SetRect(const CRect& rect) { m_rect = rect; }

  //! Whether the sink was offered no format, as another sink held the display plane or Kodi
  //! declined frames; such a sink never holds the plane.
  bool IsRefused() const { return m_refused; }
  void Refuse() { m_refused = true; }
  //! The identifier the sink sent in HELLO.
  const std::string& VideoId() const { return m_videoId; }
  //! Set the identifier the sink sent in HELLO.
  void SetVideoId(std::string videoId) { m_videoId = std::move(videoId); }

private:
  int m_fd;
  CRect m_rect;
  bool m_refused{false};
  std::string m_videoId;
};

/*!
 * \brief A frame a video sink handed over. Kodi scans it out from the sink's memory, and the sink
 * gets it back once the frame returns to its pool.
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

  const WebVideoFormat& GetWebFormat() const { return m_format; }

  // implementation of CVideoBufferDRMPRIME
  uint32_t GetWidth() const override { return m_width; }
  uint32_t GetHeight() const override { return m_height; }
  AVDRMFrameDescriptor* GetDescriptor() const override;

private:
  std::shared_ptr<CWebVideoConnection> m_connection;
  uint32_t m_frameId{0};
  uint32_t m_width{0};
  uint32_t m_height{0};
  WebVideoFormat m_format;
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
 * \brief Serves the kodi-web-video socket the engine's video sinks connect to, so that the video
 * of a page is shown on Kodi's video layer underneath the page.
 *
 * Kodi declines frames until it accepts them. The first sink to say hello while Kodi accepts holds
 * the display plane until its connection closes; a sink that says hello meanwhile, or while Kodi
 * declines, is offered no format, and none of its frames is shown. While Kodi prepares to accept,
 * the reply to a sink's first hello waits until Kodi accepts or declines.
 */
class CWebVideoServer : private CThread
{
public:
  CWebVideoServer();
  ~CWebVideoServer() override;

  /*!
   * \brief Serve the sinks at path.
   * \param formats the DRM formats and modifiers the video plane scans out
   * \param dmaHeap names, when a sink connects, the node in /dev/dma_heap whose buffers the display
   * shows, or none
   */
  bool Start(const std::string& path,
             std::vector<std::pair<uint32_t, uint64_t>> formats,
             std::function<std::string()> dmaHeap);
  void Stop();
  const std::string& GetPath() const { return m_path; }

  //! Send the video to the observer, none with nullptr; any thread.
  void SetObserver(IWebVideoObserver* observer);

  //! Show the frames of the sink holding the plane, and offer the formats to a sink that says hello
  //! from now on; any thread.
  void Accept();

  //! Show no frame from now on: the sink holding the plane is told, the observer's video is cleared
  //! and a sink that says hello meanwhile is offered no format; any thread.
  void Decline();

  //! Show no frame until Accept(), which is to come once the display planes are free: the reply
  //! to the first hello of a sink waits for Accept() or Decline(); any thread.
  void PrepareAccept();
  //! Report or replace a view's video identifier; any thread.
  void SetViewVideo(WebViewId view, std::string videoId);
  //! Set the view that holds the video layer; any thread.
  void SetVideoLayerView(WebViewId view);
  //! Close sinks whose identifier was reported by the view; any thread.
  void CloseView(WebViewId view);
  //! Close all sinks for the ending engine; any thread.
  void EndEngine();

  bool IsAccepting() const { return m_acceptance == Acceptance::ACCEPTING; }

  //! Whether a sink asks for the display plane: it waits for the reply to its hello, or it holds the
  //! plane; any thread.
  bool IsAsked() const { return m_asked; }

private:
  enum class Acceptance
  {
    DECLINING,
    PREPARING,
    ACCEPTING,
  };

  void Process() override;
  void SetAcceptance(Acceptance acceptance);
  void ApplyAccepting();
  void UpdateAsked();
  void ApplyCommands();
  void Connect();
  bool Receive(const std::shared_ptr<CWebVideoConnection>& connection);
  bool IsReported(const std::shared_ptr<CWebVideoConnection>& connection) const;
  bool Hello(const std::shared_ptr<CWebVideoConnection>& connection);
  bool Reply(const std::shared_ptr<CWebVideoConnection>& connection, bool accepting);
  void Deliver(const std::shared_ptr<CWebVideoConnection>& connection,
               const kodi_web_video_frame& frame,
               const std::vector<int>& fds);
  void Clear();
  void Place(const CRect& rect);

  std::string m_path;
  int m_listenFd{-1};
  int m_stopFd{-1};
  int m_acceptingFd{-1};
  std::atomic<Acceptance> m_acceptance{Acceptance::DECLINING};
  std::atomic<bool> m_asked{false};
  std::vector<std::pair<uint32_t, uint64_t>> m_formats;
  std::function<std::string()> m_dmaHeap;
  std::shared_ptr<CWebVideoFramePool> m_pool;

  // on the server's thread only
  bool m_sinksAccepted{false};
  std::vector<std::shared_ptr<CWebVideoConnection>> m_connections;
  std::shared_ptr<CWebVideoConnection> m_shownBy;
  std::shared_ptr<CWebVideoConnection> m_holder;
  //! Sinks whose first hello waits for its reply, in the order they said it
  std::vector<std::shared_ptr<CWebVideoConnection>> m_waiting;
  struct ViewVideo
  {
    std::string current;
    std::set<std::string> identifiers;
  };
  struct Command
  {
    enum class Type
    {
      VIDEO,
      LAYER,
      CLOSE_VIEW,
      END_ENGINE
    } type;
    WebViewId view{INVALID_WEB_VIEW};
    std::string videoId;
  };
  std::map<WebViewId, ViewVideo> m_views;
  WebViewId m_layerView{INVALID_WEB_VIEW};
  CCriticalSection m_commandLock;
  std::vector<Command> m_commands;

  CCriticalSection m_observerLock;
  IWebVideoObserver* m_observer{nullptr};
};

} // namespace KODI::WEB
