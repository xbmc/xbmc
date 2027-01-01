/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDFileInfo.h"

#include "DVDInputStreams/DVDInputStream.h"
#include "DVDStreamInfo.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "VideoDecodeSession.h"
#include "VideoHdrBitstream.h"
#include "filesystem/StackDirectory.h"
#include "guilib/Texture.h"
#include "messaging/ApplicationMessenger.h"
#include "network/NetworkFileItemClassify.h"
#include "network/WakeOnAccess.h"
#include "playlists/PlayListFileItemClassify.h"
#include "pvr/utils/PVRStreamUtils.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "threads/CancellationScope.h"
#include "threads/SingleLock.h"
#include "threads/Thread.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_LIBBLURAY
#include "DVDInputStreams/DVDInputStreamBluray.h"
#endif
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDDemuxers/DVDDemux.h"
#include "DVDDemuxers/DVDDemuxFFmpeg.h"
#include "DVDDemuxers/DVDDemuxVobsub.h"
#include "DVDDemuxers/DVDFactoryDemuxer.h"
#include "DVDInputStreams/DVDFactoryInputStream.h"
#include "Process/ProcessInfo.h"
#include "Util.h"
#include "VideoRenderers/VideoShaders/ToneMappers.h"
#include "filesystem/File.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mastering_display_metadata.h>
#include <libswscale/swscale.h>
}

using namespace KODI;

namespace
{
constexpr std::chrono::seconds PROBE_TIMEOUT{30};
constexpr std::chrono::seconds PROCESS_THREAD_TIMEOUT{5};
constexpr std::chrono::milliseconds CANCEL_POLL{100};
constexpr std::chrono::seconds SHUTDOWN_WAIT{5};
constexpr int MAX_PROBE_WORKERS = 8;

using Clock = std::chrono::steady_clock;

struct ProbeState
{
  Clock::time_point deadline; //!< past it, an abandoned worker counts as stuck
  bool finished{false};
  bool waitedInVain{false}; //!< a caller already waited for it as long as the GUI may stand still
};

struct ProbeRegistry
{
  std::mutex mutex;
  std::condition_variable idle;
  //! the workers given up on that have not ended yet, by the path they probe
  std::unordered_map<std::string, std::vector<std::shared_ptr<ProbeState>>> abandoned;
  int live{0};
  std::optional<Clock::time_point> quitDeadline; //!< no probe is waited for or started after it
  bool stopping{false};
  std::atomic<bool> blockedAtStop{false};

  //! \note the mutex has to be held
  bool IsOver() const { return stopping || (quitDeadline && Clock::now() >= *quitDeadline); }
};

ProbeRegistry& Registry()
{
  static auto* registry{new ProbeRegistry};
  return *registry;
}

bool IsOver()
{
  auto& registry{Registry()};
  std::unique_lock lock(registry.mutex);
  return registry.IsOver();
}

/*!
 * \brief Whether the calling thread has to give up on a probe at once: its own thread is being
 * stopped, or the application is quitting and the time left for probes is up
 */
bool IsCancelled()
{
  const CThread* thread{CThread::GetCurrentThread()};
  return (thread && thread->IsStopRequested()) || IsOver();
}

/*!
 * \brief Whether the owner of the work the calling thread is in (CCancellationScope) has asked for
 * it long enough ago. A probe is given that long to end by itself, so that it still fills the item.
 */
bool IsReleaseDue(const std::optional<CCancellationScope::Request>& request)
{
  return request && Clock::now() >= request->since + PROCESS_THREAD_TIMEOUT;
}

bool IsProcessThread()
{
  const auto messenger{CServiceBroker::GetAppMessenger()};
  return messenger && messenger->IsProcessThread();
}

//! How long a caller waits for a probe before it gives up on it
enum class Wait
{
  SHORT_ON_PROCESS_THREAD, //!< PROBE_TIMEOUT, shortened on the application thread
  FULL_ON_PROCESS_THREAD, //!< PROBE_TIMEOUT, for a result playback fails without
};

/*!
 * \return how long to wait for a probe. The application thread gets less, as the GUI stands still
 * meanwhile, except for a result that playback fails without: the parts of a stack may be slow to
 * open.
 */
std::chrono::seconds GetProbeTimeout(Wait wait)
{
  if (wait == Wait::SHORT_ON_PROCESS_THREAD && IsProcessThread())
    return PROCESS_THREAD_TIMEOUT;
  return PROBE_TIMEOUT;
}

/*!
 * \brief Wake the host of the file a probe of \p path opens. Only the application thread shows the
 * wake-up dialog, which a worker opening the file would not.
 * \return false if the host could not be woken, or the user cancelled
 */
bool WakeHost(const std::string& path)
{
  std::string target{URIUtils::SubstitutePath(path)};
  if (URIUtils::IsStack(target))
    target = URIUtils::SubstitutePath(XFILE::CStackDirectory::GetFirstStackedFile(target));

  CURL url{target};
  while (url.HasParentInHostname())
    url = CURL{URIUtils::SubstitutePath(url.GetHostName())};

  return CWakeOnAccess::GetInstance().WakeUpHost(url);
}

enum class Reservation
{
  GRANTED,
  EXHAUSTED,
  STUCK,
  CANCELLED,
};

/*!
 * \brief Reserve a worker for a probe of \p path. While a worker given up on before its deadline
 * still runs for that path, this waits for it to end, at most until \p deadline.
 * \param required the application thread needs the result for playback: it waits for its own
 * deadline and is not held to the limit of workers
 */
Reservation ReserveWorker(const std::string& path,
                          Clock::time_point deadline,
                          bool processThread,
                          bool required)
{
  auto& registry{Registry()};
  while (true)
  {
    // asked outside the lock, as the scope's owner takes locks of its own
    const auto request{CCancellationScope::GetRequest()};
    const bool released{IsReleaseDue(request)};
    const bool cancelled{IsCancelled()};

    std::unique_lock lock(registry.mutex);
    if (registry.IsOver())
      return Reservation::EXHAUSTED;

    const auto it{registry.abandoned.find(path)};
    if (it == registry.abandoned.end())
    {
      if (cancelled || released)
        break;
      // the application thread runs one such probe at a time, and a path given up on is refused
      // afterwards, so this adds at most one worker for each blocked stack part
      if (!(processThread && required) && registry.live >= MAX_PROBE_WORKERS)
        return Reservation::EXHAUSTED;
      ++registry.live;
      return Reservation::GRANTED;
    }

    const auto now{Clock::now()};
    for (const auto& state : it->second)
    {
      if (now >= state->deadline || (processThread && !required && state->waitedInVain))
        return Reservation::STUCK;
    }
    // a thread is blocked on this load, and the worker has been waited for that long before
    if (request && request->waitedFor && std::ranges::any_of(it->second, &ProbeState::waitedInVain))
    {
      if (!cancelled)
        CCancellationScope::SetGivenUp();
      return Reservation::CANCELLED;
    }
    if (cancelled || released || now >= deadline)
    {
      if ((released && request->waitedFor) || (processThread && now >= deadline))
      {
        for (const auto& state : it->second)
          state->waitedInVain = true;
      }
      if (now >= deadline)
        return Reservation::STUCK;
      break;
    }
    registry.idle.wait_until(lock, std::min(deadline, now + CANCEL_POLL));
  }

  // only what the scope's owner asked for is done again, not what a stop or quit ended
  const auto request{CCancellationScope::GetRequest()};
  if (IsReleaseDue(request) && !IsCancelled())
    CCancellationScope::SetGivenUp();
  return Reservation::CANCELLED;
}

bool AbandonWorker(const std::string& path,
                   const std::shared_ptr<ProbeState>& state,
                   bool waitedInVain)
{
  auto& registry{Registry()};
  std::unique_lock lock(registry.mutex);
  if (state->finished)
    return false;
  state->waitedInVain = waitedInVain;
  registry.abandoned[path].emplace_back(state);
  return true;
}

void ReleaseWorker(const std::string& path, const std::shared_ptr<ProbeState>& state)
{
  auto& registry{Registry()};
  {
    std::unique_lock lock(registry.mutex);
    state->finished = true;
    if (const auto it{registry.abandoned.find(path)}; it != registry.abandoned.end())
    {
      std::erase(it->second, state);
      if (it->second.empty())
        registry.abandoned.erase(it);
    }
    --registry.live;
  }
  registry.idle.notify_all();
}

template<typename Fn>
auto RunWithTimeout(std::string_view what, const std::string& path, Wait wait, Fn&& fn)
    -> std::optional<std::invoke_result_t<std::decay_t<Fn>>>
{
  using Result = std::invoke_result_t<std::decay_t<Fn>>;
  using Promise = std::promise<std::optional<Result>>;

  if (IsCancelled())
  {
    CLog::LogF(LOGDEBUG, "{}: caller is stopping, skipping {}", what, CURL::GetRedacted(path));
    return std::nullopt;
  }
  if (IsReleaseDue(CCancellationScope::GetRequest()))
  {
    CCancellationScope::SetGivenUp();
    CLog::LogF(LOGDEBUG, "{}: caller is wanted elsewhere, skipping {}", what,
               CURL::GetRedacted(path));
    return std::nullopt;
  }

  // before a worker is reserved: the wake-up dialog processes messages, one of which may quit, and
  // StopProbes() would then wait for this thread's own reservation. Its time is not the probe's.
  const bool processThread{IsProcessThread()};
  if (processThread && !WakeHost(path))
    return std::nullopt;

  const auto timeout{GetProbeTimeout(wait)};
  auto deadline{Clock::now() + timeout};

  switch (ReserveWorker(path, deadline, processThread, wait == Wait::FULL_ON_PROCESS_THREAD))
  {
    case Reservation::GRANTED:
      break;
    case Reservation::STUCK:
      CLog::LogF(LOGDEBUG, "{}: an earlier probe of {} is still blocked, skipping", what,
                 CURL::GetRedacted(path));
      return std::nullopt;
    case Reservation::EXHAUSTED:
      CLog::LogF(LOGWARNING, "{}: probe workers exhausted or shutting down, skipping {}", what,
                 CURL::GetRedacted(path));
      return std::nullopt;
    case Reservation::CANCELLED:
      CLog::LogF(LOGDEBUG, "{}: caller is stopping, skipping {}", what, CURL::GetRedacted(path));
      return std::nullopt;
  }

  auto state{std::make_shared<ProbeState>()};
  state->deadline = deadline;
  std::thread::id worker;
  Promise promise;
  std::future<std::optional<Result>> future = promise.get_future();

  try
  {
    std::thread thread(
        [promise = std::move(promise), fn = std::forward<Fn>(fn), path, state]() mutable
        {
          {
            auto work{std::move(fn)};
            try
            {
              if (IsOver())
                promise.set_value(std::nullopt);
              else
                promise.set_value(work());
            }
            catch (...)
            {
              promise.set_exception(std::current_exception());
            }
          }
          ReleaseWorker(path, state);
        });
    worker = thread.get_id();
    thread.detach();
  }
  catch (const std::system_error& e)
  {
    ReleaseWorker(path, state);
    CLog::LogF(LOGERROR, "{}: unable to start worker for {}: {}", what, CURL::GetRedacted(path),
               e.what());
    return std::nullopt;
  }
  catch (...)
  {
    ReleaseWorker(path, state);
    throw;
  }

  // The worker may open a dialog, eg. a VFS add-on asking for a password, which only the
  // application thread can show, and may need the graphics lock to set it up
  std::optional<CSingleExit> leaveGfx;
  if (processThread)
  {
    if (auto* winSystem{CServiceBroker::GetWinSystem()}; winSystem)
      leaveGfx.emplace(winSystem->GetGfxContext());
  }

  while (future.wait_until(std::min(deadline, Clock::now() + CANCEL_POLL)) !=
         std::future_status::ready)
  {
    if (processThread)
    {
      // only what the worker sent: a play or stop request stays queued
      const auto start{Clock::now()};
      if (CServiceBroker::GetAppMessenger()->ProcessMessagesFrom(worker))
      {
        // the time a dialog was open is not the probe's
        const auto spent{Clock::now() - start};
        deadline += spent;
        auto& registry{Registry()};
        std::unique_lock lock(registry.mutex);
        state->deadline = deadline;
      }
    }

    const auto request{CCancellationScope::GetRequest()};
    const bool released{IsReleaseDue(request)};
    const bool cancelled{IsCancelled()};
    const bool expired{Clock::now() >= deadline};
    if (!cancelled && !released && !expired)
      continue;

    if (!AbandonWorker(path, state, released && request->waitedFor))
      break;

    if (expired)
    {
      CLog::LogF(LOGWARNING, "{}: no result after {}s, giving up on {}", what, timeout.count(),
                 CURL::GetRedacted(path));
    }
    else
    {
      if (released && !cancelled)
        CCancellationScope::SetGivenUp();
      CLog::LogF(LOGDEBUG, "{}: caller is stopping, giving up on {}", what,
                 CURL::GetRedacted(path));
    }
    return std::nullopt;
  }
  return future.get();
}
} // namespace

void CDVDFileInfo::BeginStopProbes()
{
  auto& registry{Registry()};
  std::unique_lock lock(registry.mutex);
  registry.quitDeadline = Clock::now() + SHUTDOWN_WAIT;
}

bool CDVDFileInfo::StopProbes()
{
  auto& registry{Registry()};
  std::unique_lock lock(registry.mutex);
  registry.stopping = true;
  CDVDDemuxFFmpeg::AbortFileInfoProbes();
  const bool drained{
      registry.idle.wait_for(lock, SHUTDOWN_WAIT, [&registry] { return registry.live == 0; })};
  if (!drained)
  {
    registry.blockedAtStop = true;
    CLog::LogF(LOGWARNING, "{} probe workers still blocked in I/O, services must not be torn down",
               registry.live);
  }
  return drained;
}

bool CDVDFileInfo::ProbesStillBlocked()
{
  return Registry().blockedAtStop.load();
}

bool CDVDFileInfo::ProbeFileDuration(const std::string& path, int& duration, unsigned int fileFlags)
{
  std::unique_ptr<CDVDDemux> demux;

  CFileItem item(path, false);
  auto input = CDVDFactoryInputStream::CreateInputStream(NULL, item, false, fileFlags);
  if (!input)
    return false;

  // A DVD can only be read through a navigator driven by a player, and the title that would
  // give a meaningful duration is not known here anyway
  if (input->IsStreamType(DVDSTREAM_TYPE_DVD) || !input->Open())
    return false;

  demux.reset(CDVDFactoryDemuxer::CreateDemuxer(input, true));
  if (!demux)
    return false;

  duration = demux->GetStreamLength();
  if (duration > 0)
    return true;
  else
    return false;
}

bool CDVDFileInfo::GetFileDuration(const std::string& path,
                                   int& duration,
                                   unsigned int fileFlags /* = 0 */)
{
  const auto result = RunWithTimeout("GetFileDuration", path, Wait::FULL_ON_PROCESS_THREAD,
                                     [path, fileFlags]
                                     {
                                       int length{0};
                                       const bool ok{ProbeFileDuration(path, length, fileFlags)};
                                       return std::pair{ok, length};
                                     });
  if (!result || !result->first)
    return false;

  duration = result->second;
  return true;
}

std::unique_ptr<CTexture> CDVDFileInfo::ExtractThumbToTexture(const CFileItem& fileItem,
                                                              int chapterNumber)
{
  if (!CanExtract(fileItem))
    return {};

  auto result =
      RunWithTimeout("ExtractThumbToTexture", fileItem.GetDynPath(), Wait::SHORT_ON_PROCESS_THREAD,
                     [item = CFileItem(fileItem), chapterNumber]
                     { return ProbeThumbToTexture(item, chapterNumber); });
  return result ? std::move(*result) : nullptr;
}

bool CDVDFileInfo::GetFileStreamDetails(CFileItem* pItem,
                                        int listingFlags /* = 0 */,
                                        CStreamDetails* probed /* = nullptr */,
                                        unsigned int fileFlags /* = 0 */)
{
  if (!pItem || !CanExtract(*pItem))
    return false;

  // The worker may outlive this call if it is abandoned on timeout, so it only touches its own
  // copies, which are handed back to the caller once it has finished
  auto work = std::make_shared<CFileItem>(*pItem);
  auto workProbed = std::make_shared<CStreamDetails>();
  const bool wantProbed{probed != nullptr};
  // the file the probe opens, as a library item has another path in each view
  std::string path;
  if (pItem->HasVideoInfoTag())
    path = pItem->GetVideoInfoTag()->m_strFileNameAndPath;
  if (path.empty() || URIUtils::IsPlugin(path))
    path = pItem->GetDynPath();

  const auto ok = RunWithTimeout("GetFileStreamDetails", path, Wait::SHORT_ON_PROCESS_THREAD,
                                 [work, workProbed, wantProbed, listingFlags, fileFlags]
                                 {
                                   return ProbeFileStreamDetails(
                                       work.get(), listingFlags,
                                       wantProbed ? workProbed.get() : nullptr, fileFlags);
                                 });
  if (!ok)
    return false;

  if (work->HasVideoInfoTag())
    pItem->GetVideoInfoTag()->m_streamDetails = work->GetVideoInfoTag()->m_streamDetails;
  if (probed)
    *probed = *workProbed;
  return *ok;
}

int DegreeToOrientation(int degrees)
{
  switch(degrees)
  {
    case 90:
      return 5;
    case 180:
      return 2;
    case 270:
      return 7;
    default:
      return 0;
  }
}

namespace
{
// The tone curve is ln(1 + k * nits) / ln(1 + k * peak) with
// k = TONE_MAP_HIGHLIGHT_COMPRESSION / TONE_MAP_REFERENCE_WHITE. It is almost linear in the shadows
// and logarithmic above, so the highlights keep their detail and the peak ends at white.
//! Reference white of PQ content in nits, ITU-R BT.2408
constexpr float TONE_MAP_REFERENCE_WHITE = 203.0f;
//! The higher the value, the more the highlights are compressed
constexpr float TONE_MAP_HIGHLIGHT_COMPRESSION = 3.0f;

bool IsBT2020HDR(const VideoPicture& picture)
{
  return picture.color_primaries == AVCOL_PRI_BT2020 &&
         (picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
          picture.color_transfer == AVCOL_TRC_ARIB_STD_B67);
}

//! Linear light to the sRGB encoding, which has a linear segment near black.
float LinearToSrgb(float linear)
{
  return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
}

//! Tone map a PQ or HLG BT.2020 picture to BT.709. libswscale's color management builds a 3D LUT
//! for every source colorspace, which takes seconds on weak CPUs, so the scaled down picture
//! is mapped pixel by pixel instead.
bool ToneMapToTexture(const VideoPicture& picture,
                      uint8_t* planes[],
                      int stride[],
                      CTexture& texture)
{
  const int width = static_cast<int>(texture.GetWidth());
  const int height = static_cast<int>(texture.GetHeight());

  SwsContext* context =
      sws_getContext(picture.iWidth, picture.iHeight, picture.videoBuffer->GetFormat(), width,
                     height, AV_PIX_FMT_RGB48, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!context)
    return false;

  sws_setColorspaceDetails(context, sws_getCoefficients(picture.color_space),
                           picture.color_range == 1 ? 1 : 0, sws_getCoefficients(AVCOL_SPC_BT709),
                           1, 0, 1 << 16, 1 << 16);
  std::vector<uint16_t> rgb(static_cast<size_t>(width) * height * 3);
  uint8_t* src[4] = {planes[0], planes[1], planes[2], nullptr};
  int srcStride[4] = {stride[0], stride[1], stride[2], 0};
  uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(rgb.data()), nullptr, nullptr, nullptr};
  int dstStride[4] = {width * 6, 0, 0, 0};
  const int rows = sws_scale(context, src, srcStride, 0, picture.iHeight, dst, dstStride);
  sws_freeContext(context);
  if (rows != height)
    return false;

  constexpr int LUT_BITS = 12;
  constexpr int LUT_SIZE = 1 << LUT_BITS;
  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;

  // Linear light, 1.0 = 10000 nits for PQ and scene light for HLG
  std::array<float, LUT_SIZE> toLinear;
  // HLG OOTF of a 1000 nit display: one gain from the scene luminance for all channels
  std::array<float, LUT_SIZE> hlgGain{};
  for (int i = 0; i < LUT_SIZE; i++)
  {
    const double v = static_cast<double>(i) / (LUT_SIZE - 1);
    if (pq)
    {
      constexpr double m1 = 2610.0 / 16384;
      constexpr double m2 = 2523.0 / 32;
      constexpr double c1 = 3424.0 / 4096;
      constexpr double c2 = 2413.0 / 128;
      constexpr double c3 = 2392.0 / 128;
      const double p = std::pow(v, 1 / m2);
      toLinear[i] = static_cast<float>(std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1 / m1));
    }
    else
    {
      // Inverse OETF
      constexpr double a = 0.17883277;
      constexpr double b = 0.28466892;
      constexpr double c = 0.55991073;
      const double e = v <= 0.5 ? v * v / 3 : (std::exp((v - c) / a) + b) / 12;
      toLinear[i] = static_cast<float>(std::min(e, 1.0));
      hlgGain[i] = static_cast<float>(0.1 * std::pow(v, 0.2));
    }
  }

  // Metadata can be missing or wrong, keep the peak in the range HDR masters are graded in
  const float peak = std::clamp(
      pq ? CToneMappers::GetPeakLuminanceValue(picture.hasDisplayMetadata, picture.displayMetadata,
                                               picture.hasLightMetadata, picture.lightMetadata)
         : 1000.0f,
      1000.0f, 10000.0f);

  const float logPeak =
      std::log1p(TONE_MAP_HIGHLIGHT_COMPRESSION * peak / TONE_MAP_REFERENCE_WHITE);
  // Indexed by the square root of the light relative to the peak, for precision in the shadows
  std::array<float, LUT_SIZE> toTone;
  std::array<uint8_t, LUT_SIZE> toDisplay;
  for (int i = 0; i < LUT_SIZE; i++)
  {
    const float s = static_cast<float>(i) / (LUT_SIZE - 1);
    const float nits = s * s * peak;
    toTone[i] =
        std::log1p(TONE_MAP_HIGHLIGHT_COMPRESSION * nits / TONE_MAP_REFERENCE_WHITE) / logPeak;
    toDisplay[i] = static_cast<uint8_t>(std::lround(LinearToSrgb(s * s) * 255.0f));
  }

  const auto display = [&toDisplay](float linear)
  {
    const float s = std::sqrt(std::clamp(linear, 0.0f, 1.0f));
    return toDisplay[static_cast<int>(s * (LUT_SIZE - 1) + 0.5f)];
  };

  const auto tone = [&toTone](float relative)
  {
    const float s = std::sqrt(std::clamp(relative, 0.0f, 1.0f));
    return toTone[static_cast<int>(s * (LUT_SIZE - 1) + 0.5f)];
  };

  const float toRelative = 10000.0f / peak;

  for (int y = 0; y < height; y++)
  {
    const uint16_t* in = rgb.data() + static_cast<size_t>(y) * width * 3;
    uint8_t* out = texture.GetPixels() + static_cast<size_t>(y) * texture.GetPitch();
    for (int x = 0; x < width; x++, in += 3, out += 4)
    {
      float r = toLinear[in[0] >> (16 - LUT_BITS)];
      float g = toLinear[in[1] >> (16 - LUT_BITS)];
      float b = toLinear[in[2] >> (16 - LUT_BITS)];
      float luma = 0.2627f * r + 0.6780f * g + 0.0593f * b;
      float gain = 1.0f;
      if (!pq)
      {
        gain = hlgGain[static_cast<int>(luma * (LUT_SIZE - 1) + 0.5f)];
        luma *= gain;
      }
      // Tone map the luminance and scale the color with it, which keeps the ratios between
      // the channels. A curve applied per channel lifts a small channel more than a bright
      // one and turns the color pale.
      if (luma > 0.0f)
        gain *= tone(luma * toRelative) / luma;
      r *= gain;
      g *= gain;
      b *= gain;
      // BT.2020 to BT.709 primaries
      const float red = 1.6605f * r - 0.5876f * g - 0.0728f * b;
      const float green = -0.1246f * r + 1.1329f * g - 0.0083f * b;
      const float blue = -0.0182f * r - 0.1006f * g + 1.1187f * b;
      // No gamut mapping: components below black or above white are clipped
      out[0] = display(blue);
      out[1] = display(green);
      out[2] = display(red);
      out[3] = 0xff;
    }
  }
  return true;
}

//! Convert a decoded picture to a BGRA texture sized for the thumbnail cache.
std::unique_ptr<CTexture> PictureToTexture(const VideoPicture& picture, const CDVDStreamInfo& hint)
{
  const unsigned int nWidth =
      std::min(picture.iDisplayWidth,
               CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_imageRes);
  double aspect =
      static_cast<double>(picture.iDisplayWidth) / static_cast<double>(picture.iDisplayHeight);
  if (hint.forced_aspect && hint.aspect != 0)
    aspect = hint.aspect;
  const auto nHeight = static_cast<unsigned int>(static_cast<double>(nWidth) / aspect);

  std::unique_ptr<CTexture> result = CTexture::CreateTexture(nWidth, nHeight);
  result->SetAlpha(false);
  result->SetOrientation(DegreeToOrientation(hint.orientation));

  uint8_t* planes[YuvImage::MAX_PLANES];
  int stride[YuvImage::MAX_PLANES];
  picture.videoBuffer->GetPlanes(planes);
  picture.videoBuffer->GetStrides(stride);

  bool converted = false;

  if (IsBT2020HDR(picture))
    converted = ToneMapToTexture(picture, planes, stride, *result);

#if LIBSWSCALE_BUILD >= AV_VERSION_INT(9, 0, 100)
  // color management builds a 3D LUT per call, which takes seconds on ARM, so keep it for
  // PQ, HLG and gamuts other than BT.709 and BT.601 that the tone mapping above did not convert
  bool colorManaged = picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
                      picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  switch (picture.color_primaries)
  {
    case AVCOL_PRI_RESERVED0:
    case AVCOL_PRI_BT709:
    case AVCOL_PRI_UNSPECIFIED:
    case AVCOL_PRI_RESERVED:
    case AVCOL_PRI_BT470BG:
    case AVCOL_PRI_SMPTE170M:
    case AVCOL_PRI_SMPTE240M:
      break;
    default:
      colorManaged = true;
      break;
  }

  if (!converted && colorManaged)
  {
    AVFrame* srcFrame = av_frame_alloc();
    AVFrame* dstFrame = av_frame_alloc();
    SwsContext* sws = sws_alloc_context();
    if (srcFrame && dstFrame && sws)
    {
      srcFrame->width = static_cast<int>(picture.iWidth);
      srcFrame->height = static_cast<int>(picture.iHeight);
      srcFrame->format = picture.videoBuffer->GetFormat();
      for (int i = 0; i < YuvImage::MAX_PLANES; i++)
      {
        srcFrame->data[i] = planes[i];
        srcFrame->linesize[i] = stride[i];
      }
      srcFrame->colorspace = picture.color_space;
      srcFrame->color_range = picture.color_range == 1 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
      srcFrame->color_primaries = picture.color_primaries;
      srcFrame->color_trc = picture.color_transfer;
      srcFrame->chroma_location = picture.chroma_position;

      if (picture.hasDisplayMetadata)
      {
        AVMasteringDisplayMetadata* mdm = av_mastering_display_metadata_create_side_data(srcFrame);
        if (mdm)
          *mdm = picture.displayMetadata;
      }
      if (picture.hasLightMetadata)
      {
        AVContentLightMetadata* clm = av_content_light_metadata_create_side_data(srcFrame);
        if (clm)
          *clm = picture.lightMetadata;
      }

      dstFrame->width = static_cast<int>(nWidth);
      dstFrame->height = static_cast<int>(nHeight);
      dstFrame->format = AV_PIX_FMT_BGRA;
      dstFrame->data[0] = result->GetPixels();
      dstFrame->linesize[0] = static_cast<int>(result->GetPitch());
      dstFrame->colorspace = AVCOL_SPC_RGB;
      dstFrame->color_range = AVCOL_RANGE_JPEG;
      dstFrame->color_primaries = AVCOL_PRI_BT709;
      dstFrame->color_trc = AVCOL_TRC_BT709;

      sws->flags = SWS_BILINEAR;
      sws->intent = SWS_INTENT_PERCEPTUAL;

      const int res = sws_scale_frame(sws, dstFrame, srcFrame);
      if (res < 0)
        CLog::LogF(LOGWARNING, "sws_scale_frame failed ({}), using legacy conversion", res);
      else
        converted = true;
    }
    sws_free_context(&sws);
    av_frame_free(&srcFrame);
    av_frame_free(&dstFrame);
  }
#endif

  if (!converted)
  {
    struct SwsContext* context =
        sws_getContext(picture.iWidth, picture.iHeight, picture.videoBuffer->GetFormat(), nWidth,
                       nHeight, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);

    if (context)
    {
      // dstRange is ignored for RGB destinations; the tables drive YUV->RGB
      sws_setColorspaceDetails(context, sws_getCoefficients(picture.color_space),
                               picture.color_range == 1 ? 1 : 0,
                               sws_getCoefficients(AVCOL_SPC_BT709), 1, 0, 1 << 16, 1 << 16);
      uint8_t* src[4] = {planes[0], planes[1], planes[2], 0};
      int srcStride[] = {stride[0], stride[1], stride[2], 0};
      uint8_t* dst[] = {result->GetPixels(), 0, 0, 0};
      int dstStride[] = {static_cast<int>(result->GetPitch()), 0, 0, 0};
      const int rows = sws_scale(context, src, srcStride, 0, picture.iHeight, dst, dstStride);
      sws_freeContext(context);
      if (rows > 0)
        converted = true;
      else
        CLog::LogF(LOGWARNING, "sws_scale failed ({}), no thumbnail", rows);
    }
  }

  if (!converted)
    result.reset();

  return result;
}

} // namespace

std::unique_ptr<CTexture> CDVDFileInfo::ProbeThumbToTexture(const CFileItem& fileItem,
                                                            int chapterNumber)
{
  if (!CanExtract(fileItem))
    return {};

  const std::string redactPath = CURL::GetRedacted(fileItem.GetPath());
  auto start = std::chrono::steady_clock::now();

  std::optional<VideoDecodeSession> session =
      OpenVideoDecodeSession(fileItem, CODEC_FORCE_SOFTWARE, redactPath);
  if (!session)
    return {};

  int packetsTried = 0;

  std::unique_ptr<CTexture> result{};
  // Thumbnail position: the chapter start, or one third in
  const int nTotalLen = session->demuxer->GetStreamLength();
  const bool seekToChapter = chapterNumber > 0 && session->demuxer->GetChapterCount() > 0;
  const int64_t nSeekTo =
      seekToChapter ? session->demuxer->GetChapterPos(chapterNumber).count() : nTotalLen / 3;

  VideoPicture picture = {};
  if (SeekAndDecodePictureAt(*session->demuxer, *session->codec, session->videoStream, nSeekTo,
                             redactPath, picture, packetsTried))
    result = PictureToTexture(picture, session->hint);
  else
    CLog::LogF(LOGDEBUG, "decode failed in {} after {} packets.", redactPath, packetsTried);

  auto end = std::chrono::steady_clock::now();
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
  CLog::LogF(LOGDEBUG, "measured {} ms to extract thumb from file <{}> in {} packets. ",
             duration.count(), redactPath, packetsTried);

  return result;
}

bool CDVDFileInfo::CanExtract(const CFileItem& fileItem)
{
  if (fileItem.IsFolder())
    return false;

  if ((URIUtils::IsPVR(fileItem.GetPath()) &&
       !PVR::UTILS::ProvidesStreamForMetaDataExtraction(fileItem)) ||
      // plugin path not fully resolved
      URIUtils::IsPlugin(fileItem.GetDynPath()) || URIUtils::IsUPnP(fileItem.GetPath()) ||
      NETWORK::IsInternetStream(fileItem) || VIDEO::IsDiscStub(fileItem) ||
      PLAYLIST::IsPlayList(fileItem))
    return false;

  // mostly can't extract from discs and files from discs.
  if (URIUtils::IsBlurayPath(fileItem.GetPath()) || VIDEO::IsBDFile(fileItem) || fileItem.IsDVD() ||
      fileItem.IsDiscImage() || VIDEO::IsDVDFile(fileItem, false, true))
    return false;

  // A resolved disc item keeps the disc file in its path while its dynpath is the bluray://
  // playlist, so the checks above (which look at one or the other) can miss it
  if (URIUtils::IsBlurayPath(fileItem.GetDynPath()) ||
      URIUtils::IsOpticalMediaFile(fileItem.GetPath()) || URIUtils::IsDiscImage(fileItem.GetPath()))
    return false;

  // ..nor from a stack still holding unresolved disc parts.
  // A stack of bluray:// playlists is extractable and DemuxerToStreamDetails() sums their durations
  if (URIUtils::IsDiscImageStack(fileItem.GetDynPath()))
    return false;

  return IsExtractableLocation(fileItem.GetDynPath());
}

bool CDVDFileInfo::IsExtractableLocation(const std::string& path)
{
  // For HTTP/FTP we only allow extraction when on a LAN
  return !URIUtils::IsRemote(path) || URIUtils::IsOnLAN(path) ||
         (!URIUtils::IsFTP(path) && !URIUtils::IsHTTP(path));
}

/**
 * \brief Open the item pointed to by pItem and extract streamdetails
 * \return true if the stream details have changed
 */
bool CDVDFileInfo::ProbeFileStreamDetails(CFileItem* pItem,
                                          int listingFlags,
                                          CStreamDetails* probed,
                                          unsigned int fileFlags)
{
  if (!pItem)
    return false;

  if (!CanExtract(*pItem))
    return false;

  std::string strFileNameAndPath;
  if (pItem->HasVideoInfoTag())
    strFileNameAndPath = pItem->GetVideoInfoTag()->m_strFileNameAndPath;

  // An add-on's url can only be opened once resolved, which only the dynpath holds
  if (URIUtils::IsPlugin(strFileNameAndPath))
  {
    if (pItem->GetDynPath() == pItem->GetPath())
      return false;
    strFileNameAndPath = pItem->GetDynPath();
  }

  if (strFileNameAndPath.empty())
    strFileNameAndPath = pItem->GetDynPath();

  std::string playablePath = strFileNameAndPath;
  if (URIUtils::IsStack(playablePath))
    playablePath = XFILE::CStackDirectory::GetFirstStackedFile(playablePath);

  CFileItem item(playablePath, false);
  item.SetMimeTypeForInternetFile();
  auto pInputStream = CDVDFactoryInputStream::CreateInputStream(NULL, item, false, fileFlags);
  if (!pInputStream)
    return false;

  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) || !pInputStream->Open())
  {
    return false;
  }

  CDVDDemux* pDemuxer = CDVDFactoryDemuxer::CreateDemuxer(pInputStream, true);
  if (pDemuxer)
  {
    // Filled locally and published once, as the item may be shown while its streams are probed
    CStreamDetails details;
    bool retVal =
        DemuxerToStreamDetails(pInputStream, pDemuxer, details, strFileNameAndPath, fileFlags);
    if (probed)
      *probed = details;

    if (!pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
      ProcessExternalSubtitles(*pItem, details, listingFlags);

    pItem->GetVideoInfoTag()->m_streamDetails = details;

    delete pDemuxer;
    return retVal;
  }
  else
  {
    return false;
  }
}

bool CDVDFileInfo::DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                          CDVDDemux* pDemuxer,
                                          const std::vector<CStreamDetailSubtitle>& subs,
                                          CStreamDetails& details)
{
  bool result = DemuxerToStreamDetails(pInputStream, pDemuxer, details);
  for (unsigned int i = 0; i < subs.size(); i++)
  {
    CStreamDetailSubtitle* sub = new CStreamDetailSubtitle();
    sub->m_language = subs[i].m_language;
    sub->m_flags = subs[i].m_flags;
    sub->SetSource(CStreamDetail::MEDIA);
    details.AddStream(sub);
    result = true;
  }
  return result;
}

//! Decodes the first keyframe at the probe's place, the decoder skipping every other picture, or the
//! first usable picture when the keyframe gives none.
//! \param hint the stream's, taken before any of its packets are read
static bool GetDetailsFromKeyframe(CDVDStreamInfo& hint,
                                   int videoStream,
                                   CDVDDemux* demuxer,
                                   const std::string& redactPath,
                                   CStreamDetailVideo& vDetail)
{
  std::unique_ptr<CProcessInfo> processInfo(CProcessInfo::CreateInstance());
  // Only the picture's side data is read, so it is taken in the decoder's own format
  std::vector<AVPixelFormat> pixFmts{AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV420P10,
                                     AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV422P10,
                                     AV_PIX_FMT_YUV444P, AV_PIX_FMT_YUV444P10};
  processInfo->SetPixFormats(pixFmts);

  const auto openCodec = [&](int codecOptions)
  {
    hint.codecOptions = CODEC_FORCE_SOFTWARE | codecOptions;
    return CDVDFactoryCodec::CreateVideoCodec(hint, *processInfo);
  };

  std::unique_ptr<CDVDVideoCodec> videoCodec;
  VideoPicture picture = {};
  int packetsTried = 0;
  if (!SeekAndDecodeKeyframeAt(*demuxer, openCodec, videoStream, demuxer->GetStreamLength() / 5,
                               redactPath, videoCodec, picture, packetsTried))
  {
    CLog::LogF(LOGERROR, "no picture decoded after {} packets", packetsTried);
    return false;
  }

  vDetail.m_strHdrType = CStreamDetails::HdrTypeToString(picture.hdrType);
  vDetail.m_strHdrTypeAlt = CStreamDetails::HdrTypeToString(picture.hdrTypeAlt);
  if (vDetail.m_strHdrDetail.find("7") != std::string::npos)
    vDetail.m_strHdrDetail += picture.strDVELType;
  return true;
}

bool CDVDFileInfo::SetStreamHdrDetails(const CDemuxStreamVideo& stream, CStreamDetailVideo& details)
{
  details.m_strHdrType = CStreamDetails::HdrTypeToString(stream.hdr_type);
  if (stream.hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    details.m_strHdrDetail =
        stream.dovi.dv_profile == 0 ? "" : std::to_string(static_cast<int>(stream.dovi.dv_profile));
    // distinguish HDR10 from HLG base
    if (stream.dovi.dv_profile == 8)
    {
      details.m_strHdrDetail += ".";
      details.m_strHdrDetail +=
          std::to_string(static_cast<int>(stream.dovi.dv_bl_signal_compatibility_id));
      if (stream.dovi.dv_bl_signal_compatibility_id == 4)
        details.m_strHdrTypeAlt = "hlg";
    }
  }
  return stream.hdr_type != StreamHdrType::HDR_TYPE_NONE &&
         stream.hdr_type != StreamHdrType::HDR_TYPE_HLG && stream.dovi.dv_profile != 5 &&
         stream.dovi.dv_profile <= 10 && details.m_strHdrTypeAlt != "hlg";
}

bool CDVDFileInfo::SetPictureHdrDetails(const CDemuxStreamVideo& stream,
                                        const std::string& redactPath,
                                        const VideoPacketReader& readPackets,
                                        CStreamDetailVideo& details)
{
  // The enhancement layer of profile 7 is told by the decoded keyframe, from its RPU
  if (details.m_strHdrDetail.find("7") != std::string::npos ||
      !KODI::VIDEO::CanReadKeyframeHdr10Plus(stream.codec))
    return false;

  // The demuxer may replace the stream while its packets are read (CDVDDemuxFFmpeg::Read(), when
  // its size changes), so nothing of it is used once they are
  const StreamHdrType streamHdrType = stream.hdr_type;
  const AVCodecID codec = stream.codec;
  const std::vector<uint8_t> extraData(stream.extraData.GetData(),
                                       stream.extraData.GetData() + stream.extraData.GetSize());
  std::optional<bool> hdr10Plus;
  readPackets(
      [&](const DemuxPacket& keyframe)
      {
        hdr10Plus = KODI::VIDEO::KeyframeHasHdr10Plus(codec, extraData, keyframe);
        return false;
      });
  if (!hdr10Plus)
  {
    CLog::LogF(LOGDEBUG, "the keyframe's packet of {} doesn't tell its HDR details, decoding it",
               redactPath);
    return false;
  }

  // The decoder's picture has the stream's HDR type, and HDR10+ from its metadata
  StreamHdrType hdrType = streamHdrType;
  StreamHdrType hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  if (*hdr10Plus && hdrType == StreamHdrType::HDR_TYPE_HDR10)
    hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
  else if (*hdr10Plus && hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;

  details.m_strHdrType = CStreamDetails::HdrTypeToString(hdrType);
  details.m_strHdrTypeAlt = CStreamDetails::HdrTypeToString(hdrTypeAlt);
  CLog::LogF(LOGDEBUG, "read the HDR details of {} from its keyframe's packet", redactPath);
  return true;
}

//! Reads what GetDetailsFromKeyframe() tells from the keyframe's packet, without decoding it.
//! False when the packet doesn't tell.
static bool GetDetailsFromBitstream(CDemuxStreamVideo* stream,
                                    CDVDDemux* demuxer,
                                    const std::string& redactPath,
                                    CStreamDetailVideo& vDetail)
{
#if defined(TARGET_DARWIN_TVOS)
  // The decoder gives a picture of Dolby Vision with an HDR10 base layer the HDR10 type
  // (CDVDVideoCodecFFmpeg::GetPictureCommon()), so such a stream is decoded
  if (stream->hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION && stream->dovi.dv_profile == 8 &&
      stream->dovi.dv_bl_signal_compatibility_id == 1)
    return false;
#endif

  const int videoStream = stream->uniqueId;
  const auto readPackets = [&](const std::function<bool(const DemuxPacket&)>& take)
  {
    int packetsTried = 0;
    SeekAndReadVideoPackets(*demuxer, videoStream, demuxer->GetStreamLength() / 5, redactPath,
                            packetsTried, take);
  };
  return CDVDFileInfo::SetPictureHdrDetails(*stream, redactPath, readPackets, vDetail);
}

/* returns true if details have been added */
bool CDVDFileInfo::DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                          CDVDDemux* pDemux,
                                          CStreamDetails& details,
                                          const std::string& path,
                                          unsigned int fileFlags)
{
  bool retVal = false;
  details.Reset();

  const CURL pathToUrl(path);
  // How long the parts of a stack after the first last, which every video stream lasts too
  std::optional<int> otherPartsDuration;
  for (CDemuxStream* stream : pDemux->GetStreams())
  {
    if (stream->type == StreamType::VIDEO && !(stream->flags & AV_DISPOSITION_ATTACHED_PIC))
    {
      CStreamDetailVideo *p = new CStreamDetailVideo();
      CDemuxStreamVideo* vstream = static_cast<CDemuxStreamVideo*>(stream);
      p->m_iWidth = vstream->iWidth;
      p->m_iHeight = vstream->iHeight;
      p->m_fAspect = static_cast<float>(vstream->fAspect);
      if (p->m_fAspect == 0.0f && p->m_iHeight > 0)
        p->m_fAspect = (float)p->m_iWidth / p->m_iHeight;
      p->m_strCodec = pDemux->GetStreamCodecName(stream->demuxerId, stream->uniqueId);
      p->m_iDuration = pDemux->GetStreamLength();
      p->m_strStereoMode = vstream->stereo_mode;
      p->m_language = vstream->language;
      // look for DV EL type and/or hdr10+
      if (SetStreamHdrDetails(*vstream, *p))
      {
        const std::string redactPath = CURL::GetRedacted(path);
        // Reading the packets may replace the stream, so the decoder's hint is taken first
        CDVDStreamInfo hint(*vstream, true);
        const int videoStream = vstream->uniqueId;
        if (!GetDetailsFromBitstream(vstream, pDemux, redactPath, *p) &&
            !GetDetailsFromKeyframe(hint, videoStream, pDemux, redactPath, *p))
          CLog::LogF(LOGERROR, "Failed to get HDR details from the keyframe");
      }
      p->SetSource(CStreamDetail::MEDIA);

      // stack handling
      if (URIUtils::IsStack(path))
      {
        if (!otherPartsDuration)
        {
          CFileItemList files;
          XFILE::CStackDirectory stack;
          stack.GetDirectory(pathToUrl, files);

          // skip first path as we already know the duration
          otherPartsDuration = 0;
          for (int i = 1; i < files.Size(); i++)
          {
            int duration = 0;
            if (ProbeFileDuration(files[i]->GetDynPath(), duration, fileFlags))
              *otherPartsDuration += duration;
          }
        }
        p->m_iDuration = p->m_iDuration + *otherPartsDuration;
      }

      // finally, calculate seconds
      if (p->m_iDuration > 0)
        p->m_iDuration = p->m_iDuration / 1000;

      details.AddStream(p);

      if (details.GetVideoHdrType(1, true).length() > 0)
      {
        // add a virtual stream for the alternate HDR type
        CStreamDetailVideo* q = new CStreamDetailVideo();
        *q = *p;
        q->m_strHdrType = q->m_strHdrTypeAlt;
        // atm we use hdrDetail only for DV
        if (q->m_strHdrType != "dolbyvision")
          q->m_strHdrDetail = "";
        if (p->m_strHdrType != "dolbyvision")
          p->m_strHdrDetail = "";
        details.AddStream(q);
      }

      retVal = true;
    }

    else if (stream->type == StreamType::AUDIO)
    {
      CStreamDetailAudio *p = new CStreamDetailAudio();
      p->m_iChannels = static_cast<CDemuxStreamAudio*>(stream)->iChannels;
      p->m_language = stream->language;
      p->m_strCodec = pDemux->GetStreamCodecName(stream->demuxerId, stream->uniqueId);
      p->m_flags = stream->flags;
      p->SetSource(CStreamDetail::MEDIA);
      details.AddStream(p);
      retVal = true;
    }

    else if (stream->type == StreamType::SUBTITLE)
    {
      CStreamDetailSubtitle *p = new CStreamDetailSubtitle();
      p->m_language = stream->language;
      p->m_flags = stream->flags;
      p->SetSource(CStreamDetail::MEDIA);
      details.AddStream(p);
      retVal = true;
    }
  }  /* for iStream */

  details.DetermineBestStreams();
#ifdef HAVE_LIBBLURAY
  // correct bluray runtime. we need the duration from the input stream, not the demuxer.
  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
  {
    if (std::static_pointer_cast<CDVDInputStreamBluray>(pInputStream)->GetTotalTime() > 0)
    {
      const CStreamDetailVideo* dVideo = static_cast<const CStreamDetailVideo*>(details.GetNthStream(CStreamDetail::VIDEO, 0));
      CStreamDetailVideo* detailVideo = const_cast<CStreamDetailVideo*>(dVideo);
      if (detailVideo)
        detailVideo->m_iDuration = std::static_pointer_cast<CDVDInputStreamBluray>(pInputStream)->GetTotalTime() / 1000;
    }
  }
#endif
  return retVal;
}

void CDVDFileInfo::AddExternalSubtitles(CFileItem& item,
                                        CStreamDetails streams,
                                        int listingFlags /* = 0 */)
{
  ProcessExternalSubtitles(item, streams, listingFlags);
  item.GetVideoInfoTag()->m_streamDetails = streams;
}

void CDVDFileInfo::ProcessExternalSubtitles(const CFileItem& item,
                                            CStreamDetails& details,
                                            int listingFlags /* = 0 */)
{
  std::vector<std::string> externalSubtitles;
  const std::string videoPath = item.GetSubtitleAnchorPath();

  CUtil::ScanForExternalSubtitles(videoPath, externalSubtitles,
                                  item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr,
                                  listingFlags);

  for (const auto& externalSubtitle : externalSubtitles)
  {
    // if vobsub subtitle:
    if (URIUtils::GetExtension(externalSubtitle) == ".idx")
    {
      std::string subFile;
      if (CUtil::FindVobSubPair(externalSubtitles, externalSubtitle, subFile))
        AddExternalSubtitleToDetails(videoPath, details, externalSubtitle, subFile);
    }
    else
    {
      if (!CUtil::IsVobSub(externalSubtitles, externalSubtitle))
      {
        AddExternalSubtitleToDetails(videoPath, details, externalSubtitle);
      }
    }
  }
}

bool CDVDFileInfo::AddExternalSubtitleToDetails(const std::string &path, CStreamDetails &details, const std::string& filename, const std::string& subfilename)
{
  std::string ext = URIUtils::GetExtension(filename);
  std::string vobsubfile = subfilename;
  if(ext == ".idx")
  {
    if (vobsubfile.empty())
      vobsubfile = URIUtils::ReplaceExtension(filename, ".sub");

    CDVDDemuxVobsub v;
    if (!v.Open(filename, STREAM_SOURCE_NONE, vobsubfile))
      return false;

    const ExternalStreamInfo idxInfo = CUtil::GetExternalStreamDetailsFromFilename(path, filename);

    for(CDemuxStream* stream : v.GetStreams())
    {
      CStreamDetailSubtitle *dsub = new CStreamDetailSubtitle();
      dsub->m_language = stream->language;
      // Mirror CVideoPlayer::AddSubtitleFile: a flag in the filename overrides the demuxer,
      // so the scanner and the player agree
      dsub->m_flags = static_cast<StreamFlags>(idxInfo.flag) != StreamFlags::FLAG_NONE
                          ? static_cast<StreamFlags>(idxInfo.flag)
                          : stream->flags;
      dsub->SetSource(CStreamDetail::MEDIA);
      details.AddStream(dsub);
    }
    return true;
  }
  if(ext == ".sub")
  {
    std::string strReplace(URIUtils::ReplaceExtension(filename,".idx"));
    if (XFILE::CFile::Exists(strReplace))
      return false;
  }

  CStreamDetailSubtitle *dsub = new CStreamDetailSubtitle();
  ExternalStreamInfo info = CUtil::GetExternalStreamDetailsFromFilename(path, filename);
  dsub->m_language = info.language;
  dsub->m_flags = static_cast<StreamFlags>(info.flag);
  dsub->SetSource(CStreamDetail::MEDIA);
  details.AddStream(dsub);

  return true;
}

