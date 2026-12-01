/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AESinkDarwinEmbedded.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Sinks/darwin/CoreAudioHelpers.h"
#include "cores/AudioEngine/Sinks/darwin/EAC3Dec3Box.h"
#include "cores/AudioEngine/Utils/AERingBuffer.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "threads/Condition.h"
#include "threads/SystemClock.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include "platform/darwin/DarwinUtils.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <sstream>
#include <vector>

#import <AVFoundation/AVFoundation.h>
#include <AudioToolbox/AudioToolbox.h>
#include <unistd.h>

using namespace std::chrono_literals;

enum CAChannelIndex
{
  CAChannel_PCM_6CHAN = 0,
  CAChannel_PCM_8CHAN = 1,
  CAChannel_PCM_DD5_1 = 2,
};

static enum AEChannel CAChannelMap[3][9] = {
    {AE_CH_FL, AE_CH_FR, AE_CH_LFE, AE_CH_FC, AE_CH_BL, AE_CH_BR, AE_CH_NULL},
    {AE_CH_FL, AE_CH_FR, AE_CH_LFE, AE_CH_FC, AE_CH_SL, AE_CH_SR, AE_CH_BL, AE_CH_BR, AE_CH_NULL},
    {AE_CH_FL, AE_CH_FC, AE_CH_FR, AE_CH_BL, AE_CH_BR, AE_CH_LFE, AE_CH_NULL},
};

static std::string getAudioRoute()
{
  std::string route;
  AVAudioSession* myAudioSession = [AVAudioSession sharedInstance];
  AVAudioSessionRouteDescription* currentRoute = [myAudioSession currentRoute];
  NSString* output = [[currentRoute.outputs firstObject] portType];
  if (output)
    route = [output UTF8String];

  return route;
}

static void dumpAVAudioSessionProperties()
{
  std::string route = getAudioRoute();
  CLog::Log(LOGINFO, "{} audio route = {}", __PRETTY_FUNCTION__, route.empty() ? "NONE" : route);

  AVAudioSession* mySession = [AVAudioSession sharedInstance];

  CLog::Log(LOGINFO, "{} sampleRate {:f}", __PRETTY_FUNCTION__, [mySession sampleRate]);
  CLog::Log(LOGINFO, "{} outputLatency {:f}", __PRETTY_FUNCTION__, [mySession outputLatency]);
  CLog::Log(LOGINFO, "{} IOBufferDuration {:f}", __PRETTY_FUNCTION__, [mySession IOBufferDuration]);
  CLog::Log(LOGINFO, "{} outputNumberOfChannels {}", __PRETTY_FUNCTION__,
            static_cast<long>([mySession outputNumberOfChannels]));
  // maximumOutputNumberOfChannels provides hints to tvOS audio settings
  // if 2, then audio is set to two channel stereo. iOS return this unless hdmi connected
  // if 6, then audio is set to Digital Dolby 5.1 OR hdmi path detected sink can only handle 6 channels.
  // if 8, then audio is set to Best Quality AND hdmi path detected sink can handle 8 channels.
  CLog::Log(LOGINFO, "{} maximumOutputNumberOfChannels {}", __PRETTY_FUNCTION__,
            static_cast<long>([mySession maximumOutputNumberOfChannels]));

  //CDarwinUtils::DumpAudioDescriptions(__PRETTY_FUNCTION__);
}

static bool deactivateAudioSession(int count)
{
  if (--count < 0)
    return false;

  bool rtn = false;
  NSError* err = nullptr;
  // deactvivate the session
  AVAudioSession* mySession = [AVAudioSession sharedInstance];
  if (![mySession setActive:NO error:&err])
  {
    CLog::Log(LOGWARNING, "AVAudioSession setActive NO failed, count {}", count);
    usleep(10 * 1000);
    rtn = deactivateAudioSession(count);
  }
  else
  {
    rtn = true;
  }
  return rtn;
}

static void setAVAudioSessionProperties(NSTimeInterval bufferseconds,
                                        double samplerate,
                                        int channels)
{
  // darwin docs and technotes say,
  // deavtivate the session before changing the values
  AVAudioSession* mySession = [AVAudioSession sharedInstance];

  // need to fetch maximumOutputNumberOfChannels when active
  NSInteger maxchannels = [mySession maximumOutputNumberOfChannels];

  NSError* err = nil;
  // deactvivate the session
  if (!deactivateAudioSession(10))
    CLog::Log(LOGWARNING, "AVAudioSession setActive NO failed: {}", static_cast<long>(err.code));

  // change the number of channels
  if (channels > maxchannels)
    channels = static_cast<UInt32>(maxchannels);
  err = nil;
  [mySession setPreferredOutputNumberOfChannels:channels error:&err];
  if (err != nil)
    CLog::Log(LOGWARNING, "{} setPreferredOutputNumberOfChannels failed", __PRETTY_FUNCTION__);

  // change the sameple rate
  err = nil;
  [mySession setPreferredSampleRate:samplerate error:&err];
  if (err != nil)
    CLog::Log(LOGWARNING, "{} setPreferredSampleRate failed", __PRETTY_FUNCTION__);

  // change the i/o buffer duration
  err = nil;
  [mySession setPreferredIOBufferDuration:bufferseconds error:&err];
  if (err != nil)
    CLog::Log(LOGWARNING, "{} setPreferredIOBufferDuration failed", __PRETTY_FUNCTION__);

  // reactivate the session
  err = nil;
  if (![mySession setActive:YES error:&err])
    CLog::Log(LOGWARNING, "AVAudioSession setActive YES failed: {}", static_cast<long>(err.code));

  // check that we got the samperate what we asked for
  if (samplerate != [mySession sampleRate])
    CLog::Log(LOGWARNING, "sampleRate does not match: asked {:f}, is {:f}", samplerate,
              [mySession sampleRate]);

  // check that we got the number of channels what we asked for
  if (channels != [mySession outputNumberOfChannels])
    CLog::Log(LOGWARNING, "number of channels do not match: asked {}, is {}", channels,
              static_cast<long>([mySession outputNumberOfChannels]));
}

#pragma mark - SineWaveGenerator
/***************************************************************************************/
/***************************************************************************************/
#if DO_440HZ_TONE_TEST
static void SineWaveGeneratorInitWithFrequency(SineWaveGenerator* ctx,
                                               double frequency,
                                               double samplerate)
{
  // Given:
  //   frequency in cycles per second
  //   2*PI radians per sine wave cycle
  //   sample rate in samples per second
  //
  // Then:
  //   cycles     radians     seconds     radians
  //   ------  *  -------  *  -------  =  -------
  //   second      cycle      sample      sample
  ctx->currentPhase = 0.0;
  ctx->phaseIncrement = frequency * 2 * M_PI / samplerate;
}

static int16_t SineWaveGeneratorNextSampleInt16(SineWaveGenerator* ctx)
{
  int16_t sample = INT16_MAX * sinf(ctx->currentPhase);

  ctx->currentPhase += ctx->phaseIncrement;
  // Keep the value between 0 and 2*M_PI
  while (ctx->currentPhase > 2 * M_PI)
    ctx->currentPhase -= 2 * M_PI;

  return sample / 4;
}
static float SineWaveGeneratorNextSampleFloat(SineWaveGenerator* ctx)
{
  float sample = MAXFLOAT * sinf(ctx->currentPhase);

  ctx->currentPhase += ctx->phaseIncrement;
  // Keep the value between 0 and 2*M_PI
  while (ctx->currentPhase > 2 * M_PI)
    ctx->currentPhase -= 2 * M_PI;

  return sample / 4;
}
#endif

#pragma mark - CAAudioUnitSink
/***************************************************************************************/
/***************************************************************************************/
class CAAudioUnitSink
{
public:
  CAAudioUnitSink();
  ~CAAudioUnitSink();

  bool open(AudioStreamBasicDescription outputFormat, size_t buffer_size);
  bool close();
  bool activate();
  bool deactivate();
  void updatedelay(AEDelayStatus& status);
  double buffertime();
  unsigned int sampletrate() { return m_outputFormat.mSampleRate; };
  unsigned int write(uint8_t* data, unsigned int frames, unsigned int framesize);
  void drain();

private:
  bool setupAudio();
  void checkSessionProperties();

  // callbacks
  static OSStatus renderCallback(void* inRefCon,
                                 AudioUnitRenderActionFlags* ioActionFlags,
                                 const AudioTimeStamp* inTimeStamp,
                                 UInt32 inOutputBusNumber,
                                 UInt32 inNumberFrames,
                                 AudioBufferList* ioData);

  bool m_setup;
  bool m_activated = false;
  // Outlives the sink so a late route change notification never touches a deleted sink
  struct RouteChangeContext
  {
    std::mutex lock;
    CAAudioUnitSink* sink = nullptr;
  };
  std::shared_ptr<RouteChangeContext> m_routeChangeContext;
  id m_routeChangeObserver = nil;
  AudioUnit m_audioUnit;
  AudioStreamBasicDescription m_outputFormat;
  AERingBuffer* m_buffer = nullptr;

  // written on a route change notification while AE reads it
  std::atomic<Float32> m_totalLatency{0.0f};

  unsigned int m_sampleRate;
  unsigned int m_frameSize;

  std::atomic<bool> m_started;

  CAESpinSection m_render_section;
  std::atomic<int64_t> m_render_timestamp;
};

CAAudioUnitSink::CAAudioUnitSink() : m_started(false), m_render_timestamp(0)
{
}

CAAudioUnitSink::~CAAudioUnitSink()
{
  close();
}

bool CAAudioUnitSink::open(AudioStreamBasicDescription outputFormat, size_t buffer_size)
{
  m_setup = false;
  m_outputFormat = outputFormat;
  m_sampleRate = static_cast<unsigned int>(outputFormat.mSampleRate);
  m_frameSize = outputFormat.mChannelsPerFrame * outputFormat.mBitsPerChannel / 8;

  m_buffer = new AERingBuffer(static_cast<unsigned int>(buffer_size));

  return setupAudio();
}

bool CAAudioUnitSink::close()
{
  deactivate();
  delete m_buffer;
  m_buffer = NULL;

  m_started = false;
  return true;
}

bool CAAudioUnitSink::activate()
{
  if (!m_activated)
  {
    if (setupAudio())
    {
      AudioOutputUnitStart(m_audioUnit);
      m_activated = true;
    }
  }

  return m_activated;
}

bool CAAudioUnitSink::deactivate()
{
  if (m_routeChangeObserver)
  {
    [[NSNotificationCenter defaultCenter] removeObserver:m_routeChangeObserver];
    m_routeChangeObserver = nil;

    // waits for a notification block that is still running
    std::lock_guard<std::mutex> lock(m_routeChangeContext->lock);
    m_routeChangeContext->sink = nullptr;
  }

  if (m_activated)
  {
    AudioUnitReset(m_audioUnit, kAudioUnitScope_Global, 0);

    // this is a delayed call, the OS will block here
    // until the audio unit actually is stopped.
    AudioOutputUnitStop(m_audioUnit);

    // detach the render callback on the unit
    AURenderCallbackStruct callbackStruct = {};
    AudioUnitSetProperty(m_audioUnit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                         0, &callbackStruct, sizeof(callbackStruct));

    AudioUnitUninitialize(m_audioUnit);
    AudioComponentInstanceDispose(m_audioUnit), m_audioUnit = nullptr;

    m_setup = false;
    m_activated = false;
  }

  return m_activated;
}

void CAAudioUnitSink::updatedelay(AEDelayStatus& status)
{
  // return the number of audio frames in buffer, in seconds
  // use internal framesize, once written,
  // bytes in buffer are owned by CAAudioUnitSink.
  unsigned int size;
  CAESpinLock lock(m_render_section);
  do
  {
    status.tick = m_render_timestamp;
    status.delay = 0;
    if (m_buffer)
      size = m_buffer->GetReadSize();
    else
      size = 0;
  } while (lock.retry());

  // bytes to seconds
  status.delay += static_cast<double>(size) / static_cast<double>(m_frameSize) /
                  static_cast<double>(m_sampleRate);
  // add in hw delay and total latency (in seconds)
  status.delay += static_cast<double>(m_totalLatency.load());
}

double CAAudioUnitSink::buffertime()
{
  // return the number of audio frames for the total buffer size, in seconds
  // use internal framesize, buffer is owned by CAAudioUnitSink.
  double buffertime;
  buffertime =
      static_cast<double>(m_buffer->GetMaxSize()) / static_cast<double>(m_frameSize * m_sampleRate);
  return buffertime;
}

CCriticalSection mutex;
XbmcThreads::ConditionVariable condVar;

unsigned int CAAudioUnitSink::write(uint8_t* data, unsigned int frames, unsigned int framesize)
{
  // use the passed in framesize instead of internal,
  // writes are relative to AE formats. once written,
  // CAAudioUnitSink owns them.
  if (m_buffer->GetWriteSize() < frames * framesize)
  { // no space to write - wait for a bit
    std::unique_lock lock(mutex);
    auto timeout = std::chrono::milliseconds(900 * frames / m_sampleRate);
    if (!m_started)
      timeout = 4500ms;

    // we are using a timer here for being sure for timeouts
    // condvar can be woken spuriously as signaled
    XbmcThreads::EndTime<> timer(timeout);
    condVar.wait(mutex, timeout);
    if (!m_started && timer.IsTimePast())
    {
      CLog::Log(LOGERROR, "{} engine didn't start in {} ms!", __FUNCTION__, timeout.count());
      return INT_MAX;
    }
  }

  unsigned int write_frames = std::min(frames, m_buffer->GetWriteSize() / framesize);
  if (write_frames)
    m_buffer->Write(data, write_frames * framesize);

  return write_frames;
}

void CAAudioUnitSink::drain()
{
  unsigned int bytes = m_buffer->GetReadSize();
  unsigned int totalBytes = bytes;
  int maxNumTimeouts = 3;
  auto timeout = std::chrono::milliseconds(static_cast<int>(buffertime() * 1000));

  while (bytes && maxNumTimeouts > 0)
  {
    std::unique_lock lock(mutex);
    XbmcThreads::EndTime<> timer(timeout);
    condVar.wait(mutex, timeout);

    bytes = m_buffer->GetReadSize();
    // if we timeout and do not consume bytes,
    // decrease maxNumTimeouts and try again.
    if (timer.IsTimePast() && bytes == totalBytes)
      maxNumTimeouts--;
    totalBytes = bytes;
  }
}

bool CAAudioUnitSink::setupAudio()
{
  if (m_setup && m_audioUnit)
    return true;

  if (!m_routeChangeObserver)
  {
    auto context = std::make_shared<RouteChangeContext>();
    context->sink = this;
    m_routeChangeContext = context;
    m_routeChangeObserver = [[NSNotificationCenter defaultCenter]
        addObserverForName:AVAudioSessionRouteChangeNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification*) {
                  std::lock_guard<std::mutex> lock(context->lock);
                  if (context->sink)
                    context->sink->checkSessionProperties();
                }];
  }

  // Audio Unit Setup
  // Describe a default output unit.
  AudioComponentDescription description = {};
  description.componentType = kAudioUnitType_Output;
  description.componentSubType = kAudioUnitSubType_RemoteIO;
  description.componentManufacturer = kAudioUnitManufacturer_Apple;

  // Get component
  AudioComponent component;
  component = AudioComponentFindNext(nullptr, &description);
  OSStatus status = AudioComponentInstanceNew(component, &m_audioUnit);
  if (status != noErr)
  {
    CLog::Log(LOGERROR, "{} error creating audioUnit (error: {})", __PRETTY_FUNCTION__,
              static_cast<int>(status));
    return false;
  }

  // set the hw buffer size (in seconds), this affects the number of samples
  // that get rendered every time the audio callback is fired.
  double samplerate = m_outputFormat.mSampleRate;
  int channels = m_outputFormat.mChannelsPerFrame;
  NSTimeInterval bufferseconds = 1024 / m_outputFormat.mSampleRate;
  CLog::Log(LOGINFO, "{} setting channels {}", __PRETTY_FUNCTION__, channels);
  CLog::Log(LOGINFO, "{} setting samplerate {:f}", __PRETTY_FUNCTION__, samplerate);
  CLog::Log(LOGINFO, "{} setting buffer duration to {:f}", __PRETTY_FUNCTION__, bufferseconds);
  setAVAudioSessionProperties(bufferseconds, samplerate, channels);

  // Get the real output samplerate, the requested might not available
  Float64 realisedSampleRate = [[AVAudioSession sharedInstance] sampleRate];
  if (m_outputFormat.mSampleRate != realisedSampleRate)
  {
    CLog::Log(LOGINFO,
              "{} couldn't set requested samplerate {}, AudioUnit will resample to {} instead",
              __PRETTY_FUNCTION__, static_cast<int>(m_outputFormat.mSampleRate),
              static_cast<int>(realisedSampleRate));
    // if we don't want AudioUnit to resample - but instead let activeae resample -
    // reflect the realised samplerate to the output format here
    // well maybe it is handy in the future - as of writing this
    // AudioUnit was about 6 times faster then activeae ;)
    //m_outputFormat.mSampleRate = realisedSampleRate;
    //m_sampleRate = realisedSampleRate;
  }

  // Set the output stream format
  UInt32 ioDataSize = sizeof(AudioStreamBasicDescription);
  status = AudioUnitSetProperty(m_audioUnit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input,
                                0, &m_outputFormat, ioDataSize);
  if (status != noErr)
  {
    CLog::Log(LOGERROR, "{} error setting stream format on audioUnit (error: {})",
              __PRETTY_FUNCTION__, static_cast<int>(status));
    return false;
  }

  // Attach a render callback on the unit
  AURenderCallbackStruct callbackStruct = {};
  callbackStruct.inputProc = renderCallback;
  callbackStruct.inputProcRefCon = this;
  status = AudioUnitSetProperty(m_audioUnit, kAudioUnitProperty_SetRenderCallback,
                                kAudioUnitScope_Input, 0, &callbackStruct, sizeof(callbackStruct));
  if (status != noErr)
  {
    CLog::Log(LOGERROR, "{} error setting render callback for AudioUnit (error: {})",
              __PRETTY_FUNCTION__, static_cast<int>(status));
    return false;
  }

  status = AudioUnitInitialize(m_audioUnit);
  if (status != noErr)
  {
    CLog::Log(LOGERROR, "{} error initializing AudioUnit (error: {})", __PRETTY_FUNCTION__,
              static_cast<int>(status));
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(m_routeChangeContext->lock);
    checkSessionProperties();
  }

  m_setup = true;
  std::string formatString;
  CLog::Log(LOGINFO, "{} setup audio format: {}", __PRETTY_FUNCTION__,
            StreamDescriptionToString(m_outputFormat, formatString));

  dumpAVAudioSessionProperties();

  return m_setup;
}

void CAAudioUnitSink::checkSessionProperties()
{
  AVAudioSession* mySession = [AVAudioSession sharedInstance];
  const Float32 totalLatency = [mySession outputLatency] + [mySession IOBufferDuration];
  m_totalLatency = totalLatency;
  CLog::Log(LOGINFO, "{} total latency = {:f}", __PRETTY_FUNCTION__, totalLatency);
}

inline void LogLevel(unsigned int got, unsigned int wanted)
{
  static unsigned int lastReported = INT_MAX;
  if (got != wanted)
  {
    if (got != lastReported)
    {
      CLog::Log(LOGWARNING, "DARWINIOS: {}flow ({} vs {} bytes)", got > wanted ? "over" : "under",
                got, wanted);
      lastReported = got;
    }
  }
  else
    lastReported = INT_MAX; // indicate we were good at least once
}

OSStatus CAAudioUnitSink::renderCallback(void* inRefCon,
                                         AudioUnitRenderActionFlags* ioActionFlags,
                                         const AudioTimeStamp* inTimeStamp,
                                         UInt32 inOutputBusNumber,
                                         UInt32 inNumberFrames,
                                         AudioBufferList* ioData)
{
  CAAudioUnitSink* sink = (CAAudioUnitSink*)inRefCon;

  sink->m_render_section.enter();
  sink->m_started = true;

  for (unsigned int i = 0; i < ioData->mNumberBuffers; i++)
  {
    unsigned int wanted = ioData->mBuffers[i].mDataByteSize;
    unsigned int bytes = std::min(sink->m_buffer->GetReadSize(), wanted);
    sink->m_buffer->Read(static_cast<unsigned char*>(ioData->mBuffers[i].mData), bytes);
    LogLevel(bytes, wanted);

    if (bytes == 0)
    {
      // Apple iOS docs say kAudioUnitRenderAction_OutputIsSilence provides a hint to
      // the audio unit that there is no audio to process. and you must also explicitly
      // set the buffers contents pointed at by the ioData parameter to 0.
      memset(ioData->mBuffers[i].mData, 0x00, ioData->mBuffers[i].mDataByteSize);
      *ioActionFlags |= kAudioUnitRenderAction_OutputIsSilence;
    }
    else if (bytes < wanted)
    {
      // zero out what we did not copy over (underflow)
      uint8_t* empty = static_cast<uint8_t*>(ioData->mBuffers[i].mData) + bytes;
      memset(empty, 0x00, wanted - bytes);
    }
  }

  sink->m_render_timestamp = inTimeStamp->mHostTime;
  sink->m_render_section.leave();
  // tell the sink we're good for more data
  condVar.notifyAll();

  return noErr;
}

#pragma mark - CAAudioRendererSink
// tvOS has no bitstream output. Compressed AC-3 and E-AC-3 packets are handed
// to the system renderer instead, which decodes them for the current route.
class CAAudioRendererSink
{
public:
  ~CAAudioRendererSink() { close(); }

  bool open(const AEAudioFormat& format);
  void close();
  unsigned int write(const uint8_t* data, unsigned int size);
  void pause(unsigned int millis);
  double delay();
  void drain();
  void flush();

  static constexpr double MAX_QUEUED_SECONDS = 0.5;

private:
  bool createFormatDescription(const uint8_t* data, unsigned int size);
  void skipUnderrun();
  void advance(CMTime duration);
  double queued();

  AVSampleBufferAudioRenderer* m_renderer = nil;
  AVSampleBufferRenderSynchronizer* m_synchronizer = nil;
  // set on a route change that dropped the queue, read on the next write
  std::shared_ptr<std::atomic<bool>> m_flushedAutomatically;
  id m_flushObserver = nil;
  AudioStreamBasicDescription m_description = {};
  CMAudioFormatDescriptionRef m_formatDescription = nullptr;
  CMTime m_packetDuration = kCMTimeZero;
  CMTime m_written = kCMTimeZero;
  bool m_started = false;
};

bool CAAudioRendererSink::open(const AEAudioFormat& format)
{
  const CAEStreamInfo& info = format.m_streamInfo;

  m_description = {};
  m_description.mFormatID =
      info.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 ? kAudioFormatEnhancedAC3 : kAudioFormatAC3;
  m_description.mSampleRate = info.m_sampleRate;
  m_description.mChannelsPerFrame = info.m_channels;
  m_description.mFramesPerPacket =
      static_cast<UInt32>(std::lround(info.GetDuration() * info.m_sampleRate / 1000.0));
  // a packet is one syncframe, which can hold fewer than the six blocks GetDuration assumes
  if (info.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 && info.m_repeat > 1)
    m_description.mFramesPerPacket /= info.m_repeat;

  m_packetDuration = CMTimeMake(m_description.mFramesPerPacket, info.m_sampleRate);
  m_written = kCMTimeZero;
  m_started = false;

  m_renderer = [AVSampleBufferAudioRenderer new];
  m_synchronizer = [AVSampleBufferRenderSynchronizer new];
  [m_synchronizer addRenderer:m_renderer];

  auto flushed = std::make_shared<std::atomic<bool>>(false);
  m_flushedAutomatically = flushed;
  m_flushObserver = [[NSNotificationCenter defaultCenter]
      addObserverForName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification
                  object:m_renderer
                   queue:nil
              usingBlock:^(NSNotification*) {
                flushed->store(true);
              }];

  return true;
}

// Needs a packet, as the dec3 box is built from one
bool CAAudioRendererSink::createFormatDescription(const uint8_t* data, unsigned int size)
{
  std::vector<uint8_t> cookie;
  if (m_description.mFormatID == kAudioFormatEnhancedAC3)
  {
    cookie = BuildEAC3Dec3Box(data, size, static_cast<int>(m_description.mSampleRate));
    if (cookie.empty())
    {
      CLog::LogF(LOGERROR, "error building the dec3 box");
      return false;
    }
  }

  OSStatus status = CMAudioFormatDescriptionCreate(
      kCFAllocatorDefault, &m_description, 0, nullptr, cookie.size(),
      cookie.empty() ? nullptr : cookie.data(), nullptr, &m_formatDescription);
  if (status != noErr)
  {
    CLog::LogF(LOGERROR, "error creating the format description (error: {})",
               static_cast<int>(status));
    return false;
  }

  std::string formatString;
  CLog::LogF(LOGINFO, "raw audio format: {}, dec3 box of {} bytes",
             StreamDescriptionToString(m_description, formatString), cookie.size());
  return true;
}

void CAAudioRendererSink::close()
{
  if (m_flushObserver)
  {
    [[NSNotificationCenter defaultCenter] removeObserver:m_flushObserver];
    m_flushObserver = nil;
  }

  if (m_synchronizer)
  {
    [m_synchronizer setRate:0.0];
    [m_renderer flush];
    [m_synchronizer removeRenderer:m_renderer atTime:kCMTimeInvalid completionHandler:nil];
    m_synchronizer = nil;
  }
  m_renderer = nil;

  if (m_formatDescription)
  {
    CFRelease(m_formatDescription);
    m_formatDescription = nullptr;
  }
}

double CAAudioRendererSink::queued()
{
  if (!m_started || m_flushedAutomatically->load())
    return 0.0;

  const double seconds =
      CMTimeGetSeconds(CMTimeSubtract(m_written, CMTimebaseGetTime(m_synchronizer.timebase)));
  return std::max(seconds, 0.0);
}

// After an underrun the clock is ahead of what was written, and after an
// automatic flush what was written is no longer queued
void CAAudioRendererSink::skipUnderrun()
{
  const bool flushed = m_flushedAutomatically->exchange(false);
  // drops a packet that was queued while the renderer flushed
  if (flushed)
    [m_renderer flush];

  const CMTime now = CMTimebaseGetTime(m_synchronizer.timebase);
  if (m_started && (flushed || CMTimeCompare(now, m_written) > 0))
    m_written = now;
}

// Moves the write position on, after waiting for room in the queue
void CAAudioRendererSink::advance(CMTime duration)
{
  if (!m_started)
  {
    [m_synchronizer setRate:1.0 time:kCMTimeZero];
    m_started = true;
  }

  m_written = CMTimeAdd(m_written, duration);

  // ends well inside ActiveAE's 2 s wait for a flush sent meanwhile
  XbmcThreads::EndTime<> timer(1000ms);
  while (queued() > MAX_QUEUED_SECONDS && !timer.IsTimePast())
    usleep(5 * 1000);
}

unsigned int CAAudioRendererSink::write(const uint8_t* data, unsigned int size)
{
  @autoreleasepool
  {
    if (m_renderer.status == AVQueuedSampleBufferRenderingStatusFailed)
    {
      CLog::LogF(LOGERROR, "renderer failed: {}",
                 m_renderer.error.localizedDescription.UTF8String ?: "unknown");
      return INT_MAX;
    }

    if (!m_formatDescription && !createFormatDescription(data, size))
      return INT_MAX;

    skipUnderrun();

    CMBlockBufferRef block = nullptr;
    OSStatus status = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, size,
                                                         kCFAllocatorDefault, nullptr, 0, size,
                                                         kCMBlockBufferAssureMemoryNowFlag, &block);
    if (status == noErr)
      status = CMBlockBufferReplaceDataBytes(data, block, 0, size);

    CMSampleBufferRef sample = nullptr;
    if (status == noErr)
    {
      const size_t sampleSize = size;
      const CMSampleTimingInfo timing = {m_packetDuration, m_written, kCMTimeInvalid};
      status = CMSampleBufferCreateReady(kCFAllocatorDefault, block, m_formatDescription, 1, 1,
                                         &timing, 1, &sampleSize, &sample);
    }

    if (status == noErr)
      [m_renderer enqueueSampleBuffer:sample];

    if (sample)
      CFRelease(sample);
    if (block)
      CFRelease(block);

    if (status != noErr)
    {
      CLog::LogF(LOGERROR, "error creating the sample buffer (error: {})",
                 static_cast<int>(status));
      return INT_MAX;
    }

    advance(m_packetDuration);
  }
  return size;
}

void CAAudioRendererSink::pause(unsigned int millis)
{
  skipUnderrun();
  advance(CMTimeMake(millis, 1000));
}

double CAAudioRendererSink::delay()
{
  return queued() + [[AVAudioSession sharedInstance] outputLatency];
}

void CAAudioRendererSink::drain()
{
  skipUnderrun();
  XbmcThreads::EndTime<> timer(2000ms);
  while (queued() > 0.0 && !timer.IsTimePast())
    usleep(5 * 1000);
}

void CAAudioRendererSink::flush()
{
  [m_renderer flush];
  if (m_started)
    m_written = CMTimebaseGetTime(m_synchronizer.timebase);

  // the next packet can belong to another track, with another dec3 box
  if (m_formatDescription)
  {
    CFRelease(m_formatDescription);
    m_formatDescription = nullptr;
  }
}

#pragma mark - EnumerateDevices
/***************************************************************************************/
/***************************************************************************************/
static void EnumerateDevices(AEDeviceInfoList& list)
{
  CAEDeviceInfo device;

  device.m_deviceName = "default";
  device.m_displayName = "Default";
  device.m_displayNameExtra = "";

#if defined(TARGET_DARWIN_TVOS)
  // if not hdmi,  CAESinkDarwinEmbedded::Initialize will kick back to 2 channel PCM
  device.m_deviceType = AE_DEVTYPE_HDMI;

  // only the formats the system can decode, see CAAudioRendererSink
  device.m_wantsIECPassthrough = false;
  device.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_AC3);
  device.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_EAC3);
  device.m_dataFormats.push_back(AE_FMT_RAW);

  // add channel info
  NSInteger maxChannels = [[AVAudioSession sharedInstance] maximumOutputNumberOfChannels];
  if (maxChannels > 6)
    device.m_channels = AE_CH_LAYOUT_7_1;
  else
    device.m_channels = AE_CH_LAYOUT_5_1;
#else
  device.m_deviceType = AE_DEVTYPE_PCM;
  device.m_channels = AE_CH_LAYOUT_2_0;
  device.m_wantsIECPassthrough = false;
#endif

  device.m_sampleRates.push_back(44100);
  device.m_sampleRates.push_back(48000);

  device.m_dataFormats.push_back(AE_FMT_FLOAT);

  CLog::Log(LOGDEBUG, "EnumerateDevices:Device({})", device.m_deviceName);

  list.push_back(device);
}

#pragma mark - AEDeviceInfoList
/***************************************************************************************/
/***************************************************************************************/
AEDeviceInfoList CAESinkDarwinEmbedded::m_devices;

CAESinkDarwinEmbedded::CAESinkDarwinEmbedded()
{
}

CAESinkDarwinEmbedded::~CAESinkDarwinEmbedded()
{
  delete m_rawSink;
  delete m_audioSink;
}

void CAESinkDarwinEmbedded::Register()
{
  AE::AESinkRegEntry reg;
  reg.sinkName = m_sinkName;
  reg.createFunc = CAESinkDarwinEmbedded::Create;
  reg.enumerateFunc = CAESinkDarwinEmbedded::EnumerateDevicesEx;
  AE::CAESinkFactory::RegisterSink(reg);
}

std::unique_ptr<IAESink> CAESinkDarwinEmbedded::Create(std::string& device,
                                                       AEAudioFormat& desiredFormat)
{
  auto sink = std::make_unique<CAESinkDarwinEmbedded>();
  if (sink->Initialize(desiredFormat, device))
    return sink;

  return {};
}

bool CAESinkDarwinEmbedded::Initialize(AEAudioFormat& format, std::string& device)
{
  std::string route = getAudioRoute();
  // no route, no audio. bail and let AE kick back to NULL device
  if (route.empty())
    return false;

  // no device, bail and let AE kick back to NULL device
  bool found = false;
  std::string devicelower = device;
  StringUtils::ToLower(devicelower);
  for (size_t i = 0; i < m_devices.size(); i++)
  {
    if (devicelower.find(m_devices[i].m_deviceName) != std::string::npos)
    {
      m_info = m_devices[i];
      found = true;
      break;
    }
  }
  if (!found)
    return false;

#if defined(TARGET_DARWIN_TVOS)
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    m_rawSink = new CAAudioRendererSink;
    if (!m_rawSink->open(format))
    {
      Deinitialize();
      return false;
    }

    // one AddPackets call carries one packet, sized in bytes
    format.m_frameSize = 1;
    format.m_frames = 16384;
    m_format = format;
    return true;
  }
#endif

  AudioStreamBasicDescription audioFormat = {};
  audioFormat.mFormatID = kAudioFormatLinearPCM;

  // AE lies, even when we register formats we can handle,
  // it shoves everything down and it is up to the sink
  // to check/verify and kick back to what the sink supports
  format.m_dataFormat = AE_FMT_FLOAT;
  audioFormat.mFormatFlags |= kLinearPCMFormatFlagIsFloat;

  // check and correct sample rates to what we support,
  // remember, AE is a lier and we need to check/verify
  // and kick back to what the sink supports
  switch (format.m_sampleRate)
  {
    case 11025:
    case 22050:
    case 44100:
    case 88200:
    case 176400:
      if (route.find("HDMI") != std::string::npos)
        audioFormat.mSampleRate = 48000;
      else
        audioFormat.mSampleRate = 44100;
      break;
    default:
    case 8000:
    case 12000:
    case 16000:
    case 24000:
    case 32000:
    case 48000:
    case 96000:
    case 192000:
    case 384000:
      audioFormat.mSampleRate = 48000;
      break;
  }

#if defined(TARGET_DARWIN_TVOS)
  NSInteger maxChannels = [[AVAudioSession sharedInstance] maximumOutputNumberOfChannels];
#else
  // iOS is limited to stereo
  NSInteger maxChannels = 2;
  format.m_channelLayout = AE_CH_LAYOUT_2_0;
#endif
  audioFormat.mFramesPerPacket = 1; // must be 1

  // tvos supports up to 8 channels
  audioFormat.mChannelsPerFrame = format.m_channelLayout.Count();
  // clamp number of channels to what tvOS reports
  if (audioFormat.mChannelsPerFrame > static_cast<UInt32>(maxChannels))
    audioFormat.mChannelsPerFrame = (UInt32)maxChannels;

  audioFormat.mBitsPerChannel = CAEUtil::DataFormatToBits(format.m_dataFormat);
  audioFormat.mBytesPerFrame = audioFormat.mChannelsPerFrame * (audioFormat.mBitsPerChannel >> 3);
  audioFormat.mBytesPerPacket = audioFormat.mBytesPerFrame * audioFormat.mFramesPerPacket;
  audioFormat.mFormatFlags |= kLinearPCMFormatFlagIsPacked;

  // the map follows the clamped count, so a clamped 7.1 gets the same map as 5.1
  const size_t channels = audioFormat.mChannelsPerFrame;
  CAEChannelInfo channel_info;
  CAChannelIndex channel_index = CAChannel_PCM_6CHAN;
  if (maxChannels == 6 && channels == 6)
  {
    // if 6, then audio is set to Digital Dolby 5.1, need to use DD mapping
    channel_index = CAChannel_PCM_DD5_1;
  }
  else if (channels == 5)
  {
    // if 5, then audio is set to Digital Dolby 5.0, need to use DD mapping
    channel_index = CAChannel_PCM_DD5_1;
  }
  else
  {
    if (channels > 6)
      channel_index = CAChannel_PCM_8CHAN;
  }
  for (size_t chan = 0; chan < channels; ++chan)
    channel_info += CAChannelMap[channel_index][chan];
  format.m_channelLayout = channel_info;

  std::string formatString;
  CLog::Log(LOGDEBUG, "{}: AudioStreamBasicDescription: {}", __PRETTY_FUNCTION__,
            StreamDescriptionToString(audioFormat, formatString));

#if DO_440HZ_TONE_TEST
  SineWaveGeneratorInitWithFrequency(&m_SineWaveGenerator, 440.0, audioFormat.mSampleRate);
#endif

  format.m_frames = 1024;
  const size_t buffer_size = (512 * audioFormat.mBytesPerFrame) * 8;
  m_audioSink = new CAAudioUnitSink;
  m_audioSink->open(audioFormat, buffer_size);
  // reset to the realised samplerate
  format.m_sampleRate = m_audioSink->sampletrate();
  format.m_frameSize =
      format.m_channelLayout.Count() * (CAEUtil::DataFormatToBits(format.m_dataFormat) >> 3);

  m_format = format;

  if (!m_audioSink->activate())
    return false;

  return true;
}

void CAESinkDarwinEmbedded::Deinitialize()
{
  delete m_rawSink;
  m_rawSink = nullptr;
  delete m_audioSink;
  m_audioSink = nullptr;
}

void CAESinkDarwinEmbedded::GetDelay(AEDelayStatus& status)
{
  if (m_rawSink)
    status.SetDelay(m_rawSink->delay());
  else if (m_audioSink)
    m_audioSink->updatedelay(status);
  else
    status.SetDelay(0.0);
}

double CAESinkDarwinEmbedded::GetCacheTotal()
{
  if (m_rawSink)
    return CAAudioRendererSink::MAX_QUEUED_SECONDS;
  if (m_audioSink)
    return m_audioSink->buffertime();
  return 0.0;
}

unsigned int CAESinkDarwinEmbedded::AddPackets(uint8_t** data,
                                               unsigned int frames,
                                               unsigned int offset)
{
  uint8_t* buffer = data[0] + (offset * m_format.m_frameSize);
  if (m_rawSink)
    return m_rawSink->write(buffer, frames);
#if DO_440HZ_TONE_TEST
  if (m_format.m_dataFormat == AE_FMT_FLOAT)
  {
    float* samples = static_cast<float*>(buffer);
    for (unsigned int j = 0; j < frames; j++)
    {
      float sample = SineWaveGeneratorNextSampleFloat(&m_SineWaveGenerator);
      *samples++ = sample;
      *samples++ = sample;
    }
  }
  else
  {
    int16_t* samples = (int16_t*)buffer;
    for (unsigned int j = 0; j < frames; j++)
    {
      int16_t sample = SineWaveGeneratorNextSampleInt16(&m_SineWaveGenerator);
      *samples++ = sample;
      *samples++ = sample;
    }
  }
#endif
  if (m_audioSink)
    return m_audioSink->write(buffer, frames, m_format.m_frameSize);
  return 0;
}

void CAESinkDarwinEmbedded::AddPause(unsigned int millis)
{
  if (m_rawSink)
    m_rawSink->pause(millis);
}

void CAESinkDarwinEmbedded::Drain()
{
  if (m_rawSink)
    m_rawSink->drain();
  if (m_audioSink)
    m_audioSink->drain();
}

void CAESinkDarwinEmbedded::Flush()
{
  if (m_rawSink)
    m_rawSink->flush();
}

bool CAESinkDarwinEmbedded::HasVolume()
{
  return false;
}

void CAESinkDarwinEmbedded::EnumerateDevicesEx(AEDeviceInfoList& list, bool force)
{
  m_devices.clear();
  EnumerateDevices(m_devices);
  list = m_devices;
}
