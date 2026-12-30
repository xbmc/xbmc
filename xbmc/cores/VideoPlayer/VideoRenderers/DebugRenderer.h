/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugBufferGraph.h"
#include "DebugCoreUsage.h"
#include "DebugDrawThread.h"
#include "DebugFrameGraph.h"
#include "DebugFrameTime.h"
#include "DebugInfo.h"
#include "DebugNetworkGraph.h"
#include "DebugPictureGraph.h"
#include "DebugSelfCheck.h"
#include "DebugSession.h"
#include "DebugSyncGraph.h"
#include "DebugSystemInfo.h"
#include "DebugThreadGraph.h"
#include "DebugThreadUsage.h"
#include "DebugVerdict.h"
#include "OverlayRenderer.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"
#include "cores/VideoPlayer/DVDSubtitles/SubtitlesAdapter.h"
#include "cores/VideoPlayer/DVDSubtitles/SubtitlesStyle.h"
#include "utils/Geometry.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CDebugRenderer
{
public:
  CDebugRenderer();
  virtual ~CDebugRenderer();
  void Initialize();
  void Dispose();
  void SetInfo(DEBUG_INFO_PLAYER& info, const DEBUG_INFO_FRAMES& frames);
  void SetInfo(DEBUG_INFO_VIDEO& video, DEBUG_INFO_RENDER& render);
  void Render(CRect& src, CRect& dst, CRect& view);
  //! The render thread's time for the overlay in this frame, from gathering the info to Render(),
  //! and the part of it the thread actually ran
  void AddOverlayTime(std::chrono::nanoseconds total, std::chrono::nanoseconds totalCpu)
  {
    m_systemInfo.AddOverlayTime(total, m_graphicsTime, {m_graphTime, m_cpuTime, m_framesTime},
                                {m_graphDraw, m_cpuDraw, m_framesDraw}, totalCpu, m_graphicsCpu,
                                {m_graphDrawCpu, m_cpuDrawCpu, m_framesDrawCpu}, m_graphRects,
                                m_graphBytes);
  }
  void Flush();
  //! Sample everything for the recording, also what isn't shown
  void SetRecording(bool recording)
  {
    m_recording = recording;
    m_selfCheck.Reset();
  }
  //! Once a second while recording: the system, frame and thread values as "name=value"
  const std::vector<std::string>& GetRecordValues() const { return m_recordValues; }
  //! What the last second adds to the recording's summary, as far as the overlay knows it. Checks
  //! the overlay, so only once a second.
  CDebugSession::Second GetRecordSecond();
  //! Add the overlay's parts of the last Render() to the recorded frame
  void FillRecord(KODI::DEBUG_FRAME_TIME::FrameRecord& record) const;
  //! Text without libass override tags such as colours
  static std::string StripAss(const std::string& text);

protected:
  //! Lays out the text with libass on a thread of its own, as that can take longer than a frame
  class CTextLayout;
  struct TextImages;

  class CRenderer : public OVERLAY::CRenderer
  {
  public:
    CRenderer();
    ~CRenderer() override;
    void Render(int idx, float depth = 1.0f) override;
    void CreateSubtitlesStyle();
    //! The style is created again from the settings when the overlay is next shown
    void ResetStyle() { m_debugOverlayStyle.reset(); }
    //! Lay out these lines with the next Render(), because the text changed
    void SetLines(std::shared_ptr<CSubtitlesAdapter> adapter, std::vector<std::string> lines);
    //! A graphic was drawn again in this frame, so new text should wait for the next frame
    void SetGraphicsRedrawn(bool redrawn) { m_graphicsRedrawn = redrawn; }
    //! Free the laid out text, e.g. when the overlay is closed
    void ResetText();
    //! The corner of the text for the next style, see CDebugRenderer::m_textPosition
    void SetTextPosition(int position) { m_textPosition = position; }
    //! How far down the shown text reaches, as a share of the frame's height, 0 without text
    float TextBottom() const { return m_textBottom; }
    //! Where the text at the bottom starts, as a share of the frame's height, 1 without
    float TextLowerTop() const { return m_textLowerTop; }
    //! The pieces of the shown text, in the frame's pixels
    const std::vector<CRect>& TextRects() const { return m_textRects; }
    //! How long libass took for the text that Render() last put on screen, once per layout
    std::optional<std::chrono::nanoseconds> TakeLayoutTime();

  private:
    // Implementation of Observer
    void Notify(const Observable& obs, const ObservableMessage msg) override{};

    std::shared_ptr<struct KODI::SUBTITLES::STYLE::style> m_debugOverlayStyle;

    //! The text as libass last laid it out, drawn again until the text or the frame changes
    std::shared_ptr<OVERLAY::COverlay> m_text;
    std::shared_ptr<OVERLAY::COverlay> m_textSpare; //!< the text before, to reuse its textures
    //! The options the text was last requested for
    KODI::SUBTITLES::STYLE::renderOpts m_textOpts{};
    std::unique_ptr<CTextLayout> m_layout;
    //! A finished layout, which waits while a graphic was drawn again in the same frame
    std::unique_ptr<TextImages> m_ready;
    std::shared_ptr<CSubtitlesAdapter> m_adapter;
    std::vector<std::string> m_pendingLines;
    std::optional<std::chrono::nanoseconds> m_layoutTime;
    bool m_textChanged{true};
    bool m_textDropped{false}; //!< a finished layout with a new text was not shown
    int m_textPosition{0};
    bool m_graphicsRedrawn{false};
    unsigned int m_textWaited{0}; //!< frames the new text has waited for a frame without graphics
    float m_textBottom{0.0f};
    float m_textLowerTop{1.0f};
    std::vector<CRect> m_textRects;
  };

  CRenderer m_overlayRenderer;
  //! Declared before the graphics, which wait for their drawings when they are destroyed
  CDebugDrawThread m_drawThread;
  CDebugFrameGraph m_frameGraph{m_drawThread};
  CDebugThreadUsage m_threadUsage{m_drawThread};
  CDebugCoreUsage m_coreUsage{m_drawThread};
  CDebugCoreUsage::Graph m_coreGraph{CDebugCoreUsage::Graph::OFF};
  CDebugSystemInfo m_systemInfo{m_drawThread};
  bool m_systemGraph{false};
  CDebugVerdict m_verdict;
  CDebugSyncGraph m_syncGraph{m_drawThread};
  bool m_showSyncGraph{false};
  CDebugNetworkGraph m_networkGraph{m_drawThread};
  bool m_showNetworkGraph{false};
  CDebugBufferGraph m_bufferGraph{m_drawThread};
  bool m_showBufferGraph{false};
  CDebugPictureGraph m_pictureGraph{m_drawThread};
  bool m_showPictureGraph{false};
  CDebugThreadGraph m_threadGraph{m_drawThread};
  bool m_showThreadGraph{false};
  //! Only lines about problems are shown, and no graphics
  bool m_alarm{false};
  //! Whether the last Render() put these graphics on screen
  bool m_coresVisible{false};
  bool m_framesVisible{false};
  bool m_syncVisible{false};
  bool m_networkVisible{false};
  bool m_buffersVisible{false};
  bool m_picturesVisible{false};
  bool m_threadsVisible{false};
  int m_missedRefreshes{0};
  std::chrono::steady_clock::time_point m_lastMissed;
  std::chrono::steady_clock::time_point m_opened;
  std::chrono::nanoseconds m_graphicsTime{0}; //!< of the last Render()
  //! Of the frame size, CPU and frame time graphics in the last Render(), each drawn and uploaded
  std::chrono::nanoseconds m_graphTime{0};
  std::chrono::nanoseconds m_cpuTime{0};
  std::chrono::nanoseconds m_framesTime{0};
  //! The part of each of those spent drawing the pixels
  std::chrono::nanoseconds m_graphDraw{0};
  std::chrono::nanoseconds m_cpuDraw{0};
  std::chrono::nanoseconds m_framesDraw{0};
  //! The parts of the graphics' and drawing times the thread actually ran
  std::chrono::nanoseconds m_graphicsCpu{0};
  std::chrono::nanoseconds m_graphDrawCpu{0};
  std::chrono::nanoseconds m_cpuDrawCpu{0};
  std::chrono::nanoseconds m_framesDrawCpu{0};
  unsigned int m_graphRects{0}; //!< uploaded by the frame size graph in the last Render()
  size_t m_graphBytes{0}; //!< bytes uploaded by the frame size graph in the last Render()
  //! libass time of the text put on screen in the last Render(), if new text was
  std::optional<std::chrono::nanoseconds> m_lastLayout;
  bool m_showFrameGraph{false};
  bool m_recording{false};
  std::vector<std::string> m_recordValues;
  CDebugSelfCheck m_selfCheck;
  //! The lines as of the last SetInfo() and the graphics as of the last Render()
  CDebugSelfCheck::Input m_checkInput;

private:
  //! Where the graphics except the frame size graph go, stacked in the configured corner
  struct GraphicsLayout
  {
    CSize cores;
    CSize frames;
    CSize sync;
    CSize network;
    CSize buffers;
    CSize pictures;
    CSize threads;
    float margin{0.0f};
    bool right{false};
    bool bottom{false};
    bool redrawn{false}; //!< whether a graphic was drawn again and uploaded
  };
  //! Draw those graphics again and upload them where they changed
  GraphicsLayout PrepareGraphics(const CRect& view);
  void RenderGraphics(const CRect& view, const GraphicsLayout& layout);
  //! What the self-check needs to know about the lines
  void SetCheckedLines(std::vector<CDebugSelfCheck::Line> lines, bool missedRefreshes);
  //! Give libass the lines, unless they are the ones it already has
  void SetLines(std::vector<std::string> lines);

  std::shared_ptr<CSubtitlesAdapter> m_adapter;
  std::atomic_bool m_isInitialized{false};
  std::shared_ptr<CDVDOverlay> m_overlay;
  std::vector<std::string> m_lines;
  //! The corner of the text, 0 to 3 as in the setting, which applies when the overlay is opened
  int m_textPosition{0};
};
