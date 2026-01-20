/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDMessageQueue.h"
#include "DVDStreamInfo.h"
#include "IVideoPlayer.h"
#include "cores/AudioEngine/Utils/AELimiter.h"
#include "threads/Thread.h"
#include "utils/BitstreamStats.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <starfish-media-pipeline/StarfishMediaAPIs.h>

namespace ActiveAE
{
class CActiveAEBufferPool;
class CActiveAEBufferPoolResample;
} // namespace ActiveAE

namespace mediapipeline
{
struct PipelineGStreamerElements;
} // namespace mediapipeline

class CAEEncoderFFmpeg;
class CBitstreamConverter;
class CRenderManager;
class CDVDOverlayContainer;
class CDVDAudioCodec;
class StarfishMediaAPIs;

/**
 * \brief Cooperative gate for pausing a worker thread.
 *
 * The worker calls \ref Checkpoint() each loop iteration. A \ref Lock serializes
 * pause callers and waits until the worker is paused or no longer running.
 */
class CWorkerGate
{
public:
  /**
   * \brief RAII guard – pauses the worker on construction, resumes on destruction.
   */
  class Lock
  {
  public:
    explicit Lock(CWorkerGate& gate) : m_gate(gate), m_lock(gate.m_ownerMutex) { m_gate.Pause(); }
    ~Lock() { m_gate.Resume(); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

  private:
    CWorkerGate& m_gate;
    std::lock_guard<std::mutex> m_lock;
  };

  /**
   * \brief Called by the worker thread at the top of every loop iteration.
   *
   * If a pause has been requested the call blocks until the requester
   * calls Resume() (typically via Lock destruction).
   */
  void Checkpoint()
  {
    std::unique_lock lock(m_stateMutex);
    if (m_pauseRequested)
    {
      m_paused = true;
      m_condition.notify_all();
      m_condition.wait(lock, [this] { return !m_pauseRequested; });
      m_paused = false;
    }
  }

  /**
   * \brief Called by the worker thread just before it exits its loop.
   *
   * Ensures any thread blocked in Pause() is woken up.
   */
  void OnExit() { SetRunning(false); }

  /**
   * \brief Indicate whether the associated worker thread is running.
   *
   * Set to \c true before the worker loop; \ref OnExit() clears it afterward.
   */
  void SetRunning(const bool running)
  {
    const std::lock_guard lock(m_stateMutex);
    m_running = running;
    m_condition.notify_all();
  }

private:
  void Pause()
  {
    std::unique_lock lock(m_stateMutex);
    m_pauseRequested = true;
    m_condition.wait(lock, [this] { return !m_running || m_paused; });
  }

  void Resume()
  {
    const std::lock_guard lock(m_stateMutex);
    m_pauseRequested = false;
    m_condition.notify_all();
  }

  std::mutex m_ownerMutex;
  std::mutex m_stateMutex;
  std::condition_variable m_condition;
  bool m_pauseRequested{false};
  bool m_paused{false};
  bool m_running{false};
};

/**
 * @class CMediaPipelineWebOS
 * @brief WebOS media pipeline for audio/video playback.
 */
class CMediaPipelineWebOS final : public CThread
{
public:
  /**
   * @brief Construct the WebOS media pipeline.
   * @param processInfo Reference to process information.
   * @param renderManager Reference to the render manager.
   * @param clock Reference to the clock for timing.
   * @param parent Parent message queue for control messages.
   * @param overlay Overlay container for subtitle rendering.
   * @param hasAudio True if audio stream is present, false otherwise.
   */
  explicit CMediaPipelineWebOS(CProcessInfo& processInfo,
                               CRenderManager& renderManager,
                               CDVDClock& clock,
                               CDVDMessageQueue& parent,
                               CDVDOverlayContainer& overlay,
                               bool hasAudio);

  /**
   * @brief Destructor, cleans up and unloads streams.
   */
  ~CMediaPipelineWebOS() override;

  /**
   * @brief Check if a stream is supported by the pipeline.
   * @param hint stream info to check.
   * @return True if supported, false otherwise.
   */
  static bool Supports(const CDVDStreamInfo& hint);

  /**
   * @brief Flush all pending video messages.
   */
  void FlushVideoMessages();

  /**
   * @brief Flush all pending audio messages.
   */
  void FlushAudioMessages();

  /**
   * @brief Defer timeline initialization until the new file's first decodable video packet.
   * Holds audio feeding until that packet establishes the pipeline decode position.
   */
  void PrepareForNewFile();

  /**
   * @brief Pause packet feeding while continuing to process control messages.
   * Used across a stream replacement and its subsequent seek.
   */
  void SetFeedingPaused(bool paused);

  /**
   * @brief End playback and release the shared audio/video pipeline.
   * @param sync Whether to wait for the unload notification.
   */
  void Close(bool sync);

  /**
   * @brief Open an audio stream using provided hints.
   * @param audioHint Audio stream information.
   * @return True on success.
   */
  bool OpenAudioStream(CDVDStreamInfo& audioHint);

  /**
   * @brief Open a video stream using provided hints.
   * @param hint Video stream information.
   * @return True on success.
   */
  bool OpenVideoStream(CDVDStreamInfo hint);

  /**
   * @brief Close the audio stream.
   */
  void CloseAudioStream();

  /**
   * @brief Close the video stream.
   */
  void CloseVideoStream();

  /**
   * @brief Flush both audio and video pipelines.
   * @param sync If true, flush synchronously.
   */
  void Flush(bool sync);

  /**
   * @brief Discard queued packets and seek to a position in nanoseconds.
   * Requests made before loading are applied before feeding starts.
   */
  void Seek(std::chrono::nanoseconds pts);

  /**
   * @brief Check if pipeline can accept more audio data.
   * @return True if accepting audio data.
   */
  bool AcceptsAudioData() const;

  /**
   * @brief Check if pipeline can accept more video data.
   * @return True if accepting video data.
   */
  bool AcceptsVideoData() const;

  /**
   * @brief Check if there is buffered audio data.
   * @return True if audio data buffered.
   */
  bool HasAudioData() const;

  /**
   * @brief Check if there is buffered video data.
   * @return True if video data buffered.
   */
  bool HasVideoData() const;

  /**
   * @brief Check if audio subsystem is initialized.
   * @return True if initialized.
   */
  bool IsAudioInited() const;

  /**
   * @brief Check if video subsystem is initialized.
   * @return True if initialized.
   */
  bool IsVideoInited() const;

  /**
   * @brief Get current audio buffer level.
   * @return Buffer level percentage.
   */
  int GetAudioLevel() const;

  /**
   * @brief Check if playback is stalled.
   * @return True if stalled.
   */
  bool IsStalled() const;

  /**
   * @brief Send a message to the audio queue.
   * @param msg Message to send.
   * @param priority Message priority.
   */
  void SendAudioMessage(const std::shared_ptr<CDVDMsg>& msg, int priority);

  /**
   * @brief Send a message to the video queue.
   * @param msg Message to send.
   * @param priority Message priority.
   */
  void SendVideoMessage(const std::shared_ptr<CDVDMsg>& msg, int priority);

  /**
   * @brief Set playback speed.
   * @param speed Playback rate (per-mille units).
   */
  void SetSpeed(int speed);

  /**
   * @brief Get current presentation timestamp in seconds.
   * @return Current PTS (seconds).
   */
  double GetCurrentPts() const;

  /**
   * @brief Get number of audio channels configured.
   * @return Channel count.
   */
  int GetAudioChannels() const { return m_audioHint.channels; }

  /**
   * @brief Set dynamic range compression for audio playback.
   * @param drc Dynamic range compression level.
   */
  void SetDynamicRangeCompression(long drc);

  /**
   * @brief Enable or disable subtitle rendering.
   * @param enable True to enable subtitles.
   */
  void EnableSubtitle(bool enable);

  /**
   * @brief Check if subtitles are enabled.
   * @return True if enabled.
   */
  bool IsSubtitleEnabled() const;

  /**
   * @brief Get current subtitle display delay.
   * @return Delay in seconds.
   */
  double GetSubtitleDelay() const;

  /**
   * @brief Set subtitle display delay.
   * @param delay Delay in seconds.
   */
  void SetSubtitleDelay(double delay);

  /**
   * @return Video bitrate in bits per second.
   */
  int GetVideoBitrate() const;

  /**
   * @return Audio stream debug info
   */
  std::string GetAudioInfo() const;

  /**
   *
   * @return Video stream debug info
   */
  std::string GetVideoInfo() const;

  /**
   * @brief Get the resolution of the video stream
   * @param width Stream width (output parameter)
   * @param height Stream height (output parameter)
   */
  void GetVideoResolution(unsigned int& width, unsigned int& height) const;

  /**
   * @brief Get the message queue (video)
   * @return size of the queue
   */
  int GetMessageQueueVideoSize() const { return m_messageQueueVideo.GetDataSize(); }

  /**
   * @brief Get the message queue (audio)
   * @return size of the queue
   */
  int GetMessageQueueAudioSize() const { return m_messageQueueAudio.GetDataSize(); }

  /**
   * @brief Check if the GStreamer pipeline exists
   * @return true if m_pipeline is not nullptr
   */
  bool HasPipeline() const { return m_pipeline != nullptr; }

protected:
  /**
   * @brief Video processing thread loop.
   *
   * Continuously reads messages and feeds video data to the pipeline.
   */
  void Process() override;

  /**
   * @brief Audio processing thread loop.
   *
   * Continuously reads messages and feeds audio data to the pipeline.
   */
  void ProcessAudio();

private:
  void SeekPipeline(std::chrono::nanoseconds pts);

  /**
   * @brief Establish the startup or seek position from the first decodable video packet.
   */
  void PreparePlaybackPosition(std::chrono::nanoseconds pts);

  void ResetBuffers();
  void ResetTiming();

  /** @brief Notify VideoPlayer that both streams have started. */
  void SendStartedMessages() const;

  void SetDecodePosition(std::chrono::nanoseconds pts) const;
  bool CanFeedAudio() const;
  bool CanFeedVideo() const;
  bool UpdatePlaybackPosition(std::chrono::nanoseconds pts);
  void FinishSeekOnStateUpdate();
  void PollPlaybackPosition();

  /**
   * @brief Send HDR metadata to media pipeline.
   * @param hint Stream information containing HDR details.
   */
  void SetHDR(const CDVDStreamInfo& hint) const;

  /**
   * @brief Feed a video packet to the media API.
   * @param msg Demux packet wrapped in a CDVDMsg.
   * @return true if the packet was consumed, false if not.
   */
  bool FeedVideoData(const std::shared_ptr<CDVDMsg>& msg);

  /**
   * @brief Render subtitle and overlay graphics at given timestamp.
   * @param pts Presentation timestamp in seconds.
   */
  void ProcessOverlays(double pts) const;

  /**
   * @brief Feed an audio packet to the media API.
   * @param msg Demux packet wrapped in a CDVDMsg.
   * @param queueFull Whether the audio queue was full before dequeuing the packet.
   * @return true if the packet was consumed, false if not.
   */
  bool FeedAudioData(const std::shared_ptr<CDVDMsg>& msg, bool queueFull);

  /**
   * @brief Configure and load media streams into the pipeline.
   * @param videoHint Video stream information.
   * @param audioHint Audio stream information.
   * @return True if loading succeeded.
   */
  bool Load(CDVDStreamInfo videoHint, CDVDStreamInfo audioHint);

  /**
   * @brief Updates the render picture from the video hint and (re)configures the renderer.
   * @param videoHint Video stream information.
   * @param fps Frame rate, 0 if unknown.
   * @return True if the renderer was configured.
   */
  bool ConfigureRenderer(const CDVDStreamInfo& videoHint, double fps);

  /**
   * @brief Unloads the media pipeline for cleanup.
   * @param sync If true, wait for unload to complete.
   */
  void Unload(bool sync);

  /**
   * @brief Sets up audio stream parameters and transcoding if necessary.
   * @param audioHint Audio hints from demuxer
   * @param optInfo CVariant to describe audio format in
   * @return starfish codec name
   */
  std::string SetupAudio(CDVDStreamInfo& audioHint, CVariant& optInfo);

  /**
   * @brief Sets up the bitstream converter for video streams.
   * @param hint Video stream hint.
   */
  void SetupBitstreamConverter(CDVDStreamInfo& hint);

  /**
   * @brief Claims the audio device for the pipeline or hands it back to ActiveAE.
   * @param pipelineOwns True while the pipeline needs exclusive access to the audio device.
   */
  void RequestAudioDevice(bool pipelineOwns);

  /**
   * @brief Callback for media events.
   * @param type Event type identifier.
   * @param numValue Numeric associated value.
   * @param strValue String associated value.
   */
  void PlayerCallback(int32_t type, int64_t numValue, const char* strValue);

  /**
   * @brief Static trampoline for PlayerCallback.
   * @param type Event type identifier.
   * @param numValue Numeric associated value.
   * @param strValue String associated value.
   * @param data Pointer to CMediaPipelineWebOS instance.
   */
  static void PlayerCallback(int32_t type, int64_t numValue, const char* strValue, void* data);

  /**
   * @brief ACB app-switching callback.
   * @param acbId ACB context ID.
   * @param taskId Task identifier.
   * @param eventType Event category.
   * @param appState Application state value.
   * @param playState Playback state value.
   * @param reply Debug or info string.
   */
  static void AcbCallback(
      long acbId, long taskId, long eventType, long appState, long playState, const char* reply);

  /**
   * @brief Get the number of bytes in the pipeline and kodi message queue
   * @param type Stream type (audio or video)
   * @return Total number of bytes in the queue
   */
  unsigned int GetQueuedBytes(StreamType type) const;

  /**
   * @brief Get the maximum capacity of the queue in bytes
   * @param type Stream type (audio or video)
   * @return Maximum capacity of the queue in bytes
   */
  unsigned int GetQueueCapacity(StreamType type) const;

  /**
   * @brief Get the current queue level as a percentage
   * @param type Stream type (audio or video)
   * @return Current queue level as a percentage
   */
  unsigned int GetQueueLevel(StreamType type) const;

  /**
   * @brief Get the maximum supported video resolution for a given codec.
   * @param codec Codec name to query.
   * @param width Output parameter for maximum width.
   * @param height Output parameter for maximum height.
   * @param framerate Output parameter for maximum framerate.
   * @return True if the information was successfully retrieved, false otherwise.
   */
  bool GetMaxVideoResolution(const std::string& codec,
                             int& width,
                             int& height,
                             int& framerate) const;

  /** 
   * @brief Use the legacy (webOS 3 feed)
   * @param api starfish media api
   * @param payload json to feed
   */
  static std::unique_ptr<char[]> FeedLegacy(StarfishMediaAPIs* api, const char* payload);

  static constexpr std::chrono::nanoseconds NO_PTS{-1};

  enum class SeekState
  {
    NONE,
    PENDING, // Waiting for SEEKDONE.
    DONE, // Waiting for the following PLAYING or PAUSED state update.
  };

  struct AudioTiming
  {
    std::chrono::nanoseconds firstPts{NO_PTS};
    std::chrono::nanoseconds fedPts{NO_PTS};
  };

  struct Timing
  {
    AudioTiming audio{};
    std::chrono::nanoseconds fedVideoPts{NO_PTS};
    std::chrono::nanoseconds feedPosition{NO_PTS};
    bool settling{true}; // Until a position is accepted after a reset or seek.
    // Starfish keeps reporting the pre-seek position until its state update after SEEKDONE.
    SeekState seek{SeekState::NONE};
    std::chrono::steady_clock::time_point seekStart{};
  };

  std::condition_variable m_eventCondition;
  std::mutex m_eventMutex;

  mediapipeline::PipelineGStreamerElements* m_pipeline{nullptr};
  unsigned int m_webOSVersion{4};
  std::atomic<bool> m_stalled{false};
  std::atomic<bool> m_loaded{false};
  std::atomic<bool> m_feedingPaused{false};
  std::atomic<bool> m_pendingStart{false};
  std::atomic<bool> m_pendingInitialPosition{false};
  std::atomic<std::chrono::nanoseconds> m_pendingSeekPosition{NO_PTS};
  std::atomic<bool> m_subtitle{false};
  std::atomic<double> m_subtitleDelay{0.0};
  std::atomic<AVCodecID> m_transcodeCodec{AV_CODEC_ID_NONE};
  std::atomic<std::chrono::nanoseconds> m_pts{std::chrono::nanoseconds(0)};
  VideoPicture m_picture{};
  std::unique_ptr<StarfishMediaAPIs> m_mediaAPIs;
  CDVDStreamInfo m_audioHint;
  CDVDStreamInfo m_videoHint;
  std::unique_ptr<CBitstreamConverter> m_bitstream{nullptr};
  std::unique_ptr<CDVDAudioCodec> m_audioCodec{nullptr};
  std::unique_ptr<ActiveAE::CActiveAEBufferPool> m_encoderBuffers{nullptr};
  std::unique_ptr<ActiveAE::CActiveAEBufferPoolResample> m_audioResample{nullptr};
  std::unique_ptr<CAEEncoderFFmpeg> m_audioEncoder{nullptr};
  CAELimiter m_audioLimiter;
  std::atomic<unsigned long> m_droppedFrames{0};

  CWorkerGate m_videoGate;
  CWorkerGate m_audioGate;

  CDVDMessageQueue m_messageQueueAudio;
  CDVDMessageQueue m_messageQueueVideo;
  CDVDMessageQueue& m_messageQueueParent;
  CProcessInfo& m_processInfo;
  CRenderManager& m_renderManager;
  CDVDClock& m_clock;
  CDVDOverlayContainer& m_overlayContainer;
  std::atomic<bool> m_hasAudio{true};

  std::mutex m_audioDeviceMutex;
  bool m_ownsAudioDevice{false};

  std::atomic<bool> m_videoClosed{true};
  std::atomic<bool> m_audioClosed{true};

  mutable std::mutex m_timingMutex;
  Timing m_timing{}; // Protected by m_timingMutex.
  std::atomic<std::chrono::nanoseconds> m_lastRenderPts{NO_PTS};

  BitstreamStats m_audioStats{};
  BitstreamStats m_videoStats{};

  std::thread m_audioThread;
};
