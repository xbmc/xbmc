/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDClock.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDMessageQueue.h"
#include "DVDOverlayContainer.h"
#include "DVDStreamInfo.h"
#include "IVideoPlayer.h"
#include "LiveGeometryMonitor.h"
#include "PTSTracker.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"
#include "utils/BitstreamStats.h"

#include <atomic>
#include <chrono>
#include <list>
#include <memory>
#include <string>

#define DROP_DROPPED 1
#define DROP_VERYLATE 2
#define DROP_BUFFER_LEVEL 4

struct AVCodecContext;
struct AVCodecParserContext;
struct DemuxPacket;

class CDemuxStreamVideo;
class CVideoSettings;

class CDroppingStats
{
public:
  void Reset();
  void AddOutputDropGain(double pts, int frames);
  struct CGain
  {
    int frames;
    double pts;
  };
  std::deque<CGain> m_gain;
  int m_totalGain;
  double m_lastPts;
};

class CVideoPlayerVideo : public CThread, public IDVDStreamPlayerVideo
{
public:
  CVideoPlayerVideo(CDVDClock* pClock,
                    CDVDOverlayContainer* pOverlayContainer,
                    CDVDMessageQueue& parent,
                    CRenderManager& renderManager,
                    CProcessInfo& processInfo,
                    double messageQueueTimeSize);
  ~CVideoPlayerVideo() override;

  bool OpenStream(CDVDStreamInfo hint) override;
  void CloseStream(bool bWaitForBuffers) override;
  void Flush(bool sync) override;
  bool AcceptsData() const override;
  bool HasData() const override;
  bool IsInited() const override;
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override;
  void FlushMessages() override;

  void EnableSubtitle(bool bEnable) override { m_bRenderSubs = bEnable; }
  bool IsSubtitleEnabled() override { return m_bRenderSubs; }
  double GetSubtitleDelay() override { return m_iSubtitleDelay; }
  void SetSubtitleDelay(double delay) override { m_iSubtitleDelay = delay; }
  bool IsStalled() const override { return m_stalled; }
  bool IsRewindStalled() const override { return m_rewindStalled; }
  double GetCurrentPts() override;
  double GetOutputDelay() override; /* returns the expected delay, from that a packet is put in queue */
  std::string GetPlayerInfo() override;
  int GetVideoBitrate() override;
  void SetSpeed(int iSpeed) override;
  std::string GetContentGeometryInfo() override { return m_liveGeometry.GetDebugInfo(); }
  std::string GetDecoderInfo() override;
  DEBUG_INFO_DECODER GetDecoderState() override;
  std::string GetHdrInfo() override;

  // classes
  CDVDOverlayContainer* m_pOverlayContainer;
  CDVDClock* m_pClock;

protected:

  enum EOutputState
  {
    OUTPUT_NORMAL,
    OUTPUT_ABORT,
    OUTPUT_DROPPED,
    OUTPUT_AGAIN
  };

  void OnExit() override;
  void Process() override;

  bool ProcessDecoderOutput(double &frametime, double &pts);
  void UpdatePlayerInfo();
  //! Count time spent in a call of the decoder, which gave a picture or not
  void AddDecodeTime(std::chrono::nanoseconds time, bool picture);
  void SendMessageBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority = 0);
  MsgQueueReturnCode GetMessage(std::shared_ptr<CDVDMsg>& pMsg,
                                std::chrono::milliseconds timeout,
                                int& priority);

  EOutputState OutputPicture(VideoPicture* src, const CVideoSettings& videoSettings);
  void ProcessOverlays(const VideoPicture* pSource, double pts);
  void OpenStream(CDVDStreamInfo& hint, std::unique_ptr<CDVDVideoCodec> codec);

  void ResetFrameRateCalc();
  void CalcFrameRate();
  int CalcDropRequirement(double pts);
  void ResetSeekDrop();

  double m_iSubtitleDelay;

  int m_iLateFrames;
  int m_iDroppedFrames;

  // The decoder's time for the debug overlay: summed up on the video thread over a second, then
  // published for GetDecoderInfo()
  std::chrono::steady_clock::time_point m_decodeSecondStart;
  std::chrono::nanoseconds m_decodeSum{0};
  std::chrono::nanoseconds m_decodePicture{0}; //!< since the last picture
  std::chrono::nanoseconds m_decodeMax{0}; //!< the most for one picture
  int m_decodePictures{0};
  CCriticalSection m_decodeInfoSection;
  float m_decodeMs{-1.0f}; //!< per picture, negative before the first second
  float m_decodeMaxMs{0.0f};
  int m_decodeThreads{0};
  std::string m_hdrInfo; //!< described when the stream is opened
  int m_iDroppedRequest;

  double m_fFrameRate;       //framerate of the video currently playing
  double m_fStableFrameRate; //place to store calculated framerates
  int m_iFrameRateCount;     //how many calculated framerates we stored in m_fStableFrameRate
  bool m_bAllowDrop;         //we can't drop frames until we've calculated the framerate
  int m_iFrameRateErr;       //how many frames we couldn't calculate the framerate, we give up after a while
  int m_iFrameRateLength;    //how many seconds we should measure the framerate
                             //this is increased exponentially from CVideoPlayerVideo::CalcFrameRate()

  bool m_seenKeyFrame{false}; // demuxer reports keyframes for this stream
  bool m_skipToKeyFrame{false}; // too late, packets are skipped until the next keyframe

  bool m_bFpsInvalid;        // needed to ignore fps (e.g. dvd stills)
  bool m_bRenderSubs;
  float m_fForcedAspectRatio;
  int m_speed;
  std::atomic_bool m_stalled = false;
  std::atomic_bool m_rewindStalled;
  bool m_paused;
  IDVDStreamPlayer::ESyncState m_syncState;
  std::atomic_bool m_bAbortOutput;

  // Pictures of packets dropped to reach a seek target, see ProcessDecoderOutput()
  bool m_awaitingFirstKeptPacket{true};
  bool m_seekDropping{false};
  double m_seekDropBeforePts{DVD_NOPTS_VALUE};
  int m_seekDroppedPictures{0};

  BitstreamStats m_videoStats;

  void OpenFrameTypeParser(const CDVDStreamInfo& hint);
  char GetFrameType(const DemuxPacket& packet);

  struct FrameTypeParserDeleter
  {
    void operator()(AVCodecParserContext* parser) const;
    void operator()(AVCodecContext* context) const;
  };
  bool m_collectFrameSizes{false};
  bool m_collectFrameTypes{false};
  std::unique_ptr<AVCodecParserContext, FrameTypeParserDeleter> m_frameTypeParser;
  std::unique_ptr<AVCodecContext, FrameTypeParserDeleter> m_frameTypeContext;

  CDVDMessageQueue m_messageQueue;
  CDVDMessageQueue& m_messageParent;
  CDVDStreamInfo m_hints;
  std::unique_ptr<CDVDVideoCodec> m_pVideoCodec;
  CPtsTracker m_ptsTracker;
  std::list<DVDMessageListItem> m_packets;
  //! Still to come again after the decoder was flushed or reopened
  std::list<std::shared_ptr<CDVDMsg>> m_repeatedPackets;
  CDroppingStats m_droppingStats;
  CRenderManager& m_renderManager;
  VideoPicture m_picture;
  std::string m_lastStereoMode;
  CLiveGeometryMonitor m_liveGeometry;

  EOutputState m_outputSate{OUTPUT_NORMAL};
};
