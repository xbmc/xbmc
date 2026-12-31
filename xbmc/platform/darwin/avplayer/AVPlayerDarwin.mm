/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AVPlayerDarwin.h"

#import "AVPlayerController.h"
#include "AVPlayerSubtitles.h"
#include "FairPlayConfig.h"
#import "FairPlayKeySession.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/DataCacheCore.h"
#include "cores/IPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "language/Language.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#import <AVFoundation/AVFoundation.h>

using KODI::DARWIN::StreamDetails;

namespace
{
constexpr const char* PROP_MANIFEST_HEADERS = "avplayer.manifest_headers";
constexpr const char* PROP_STREAM_HEADERS = "avplayer.stream_headers";

struct MediaOption
{
  std::string name;
  std::string language;
  int flags{StreamFlags::FLAG_NONE};
};

std::vector<MediaOption> ToOptions(AVMediaSelectionGroup* group)
{
  std::vector<MediaOption> options;
  for (AVMediaSelectionOption* option in group.options)
  {
    MediaOption mediaOption;
    mediaOption.name = option.displayName.UTF8String ?: "";
    mediaOption.language = option.extendedLanguageTag.UTF8String ?: "";
    if ([option hasMediaCharacteristic:AVMediaCharacteristicContainsOnlyForcedSubtitles])
      mediaOption.flags |= StreamFlags::FLAG_FORCED;
    if ([option
            hasMediaCharacteristic:AVMediaCharacteristicTranscribesSpokenDialogForAccessibility] &&
        [option hasMediaCharacteristic:AVMediaCharacteristicDescribesMusicAndSoundForAccessibility])
      mediaOption.flags |= StreamFlags::FLAG_HEARING_IMPAIRED;
    options.emplace_back(std::move(mediaOption));
  }
  return options;
}

void MarkGUIDirty(void*)
{
  if (CGUIComponent* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

// With the video in a layer of its own the GUI is only drawn when it changed, and it does not
// know when a subtitle did.
void RedrawGUI()
{
  static KODI::MESSAGING::ThreadMessageCallback callback{MarkGUIDirty, nullptr};
  if (const auto messenger = CServiceBroker::GetAppMessenger())
    messenger->PostMsg(TMSG_CALLBACK, -1, -1, &callback);
}

// Paced for the refresh rate, because drawing the GUI is not always held back by the display
void RedrawGUILater()
{
  static std::atomic<bool> pending{false};
  if (pending.exchange(true))
    return;
  const float fps = std::max(1.0f, CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS());
  const auto delay = static_cast<int64_t>(NSEC_PER_SEC / fps);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay), dispatch_get_main_queue(), ^{
    pending = false;
    RedrawGUI();
  });
}

// Text of the cues to show together, with ASS override tags for their styles
std::string ToAss(NSArray<NSAttributedString*>* strings)
{
  std::string text;
  for (NSAttributedString* string in strings)
  {
    __block std::string line;
    void (^appendStyledText)(NSDictionary<NSAttributedStringKey, id>*, NSRange, BOOL*) =
        ^(NSDictionary<NSAttributedStringKey, id>* attributes, NSRange range, BOOL* stop) {
          std::string styledText = [string.string substringWithRange:range].UTF8String;
          StringUtils::Replace(styledText, "{", "\\{");
          const bool italic =
              [attributes[(__bridge NSString*)kCMTextMarkupAttribute_ItalicStyle] boolValue];
          const bool bold =
              [attributes[(__bridge NSString*)kCMTextMarkupAttribute_BoldStyle] boolValue];
          if (italic)
            styledText = "{\\i1}" + styledText + "{\\i0}";
          if (bold)
            styledText = "{\\b1}" + styledText + "{\\b0}";
          line += styledText;
        };
    [string enumerateAttributesInRange:NSMakeRange(0, string.length)
                               options:0
                            usingBlock:appendStyledText];
    StringUtils::Trim(line);
    if (line.empty())
      continue;
    if (!text.empty())
      text += "\n";
    text += line;
  }
  StringUtils::Replace(text, "\r", "");
  StringUtils::Replace(text, "\n", "\\N");
  return text;
}
} // namespace

struct CAVPlayerDarwin::Impl
{
  // Set on the main thread, read from Kodi's threads
  std::mutex controllerMutex;
  KODIAVPlayerController* controller{nil};
  CAVPlayerSubtitles subtitleFiles;
  std::string path;
  std::atomic<Status> status{Status::OPENING};
  std::atomic<bool> closed{false};
  std::atomic<bool> paused{false};
  std::atomic<int64_t> time{0};
  std::atomic<int64_t> totalTime{0};

  std::mutex optionsMutex;
  std::vector<MediaOption> audio;
  std::vector<MediaOption> subtitles;
  StreamDetails details;
  int audioIndex{-1};
  // Counts the streams of the item first, then the subtitle files
  int subtitleIndex{-1};
  bool subtitleVisible{false};

  KODIAVPlayerController* GetController()
  {
    std::unique_lock lock(controllerMutex);
    return controller;
  }

  void SetController(KODIAVPlayerController* value)
  {
    std::unique_lock lock(controllerMutex);
    controller = value;
  }

  void Update(const StreamDetails& current)
  {
    std::unique_lock lock(optionsMutex);
    if (current == details)
      return;
    details = current;
    // GUI labels are refreshed only on these signals
    CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
    CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  }

  void Select(AVMediaCharacteristic characteristic, int index)
  {
    KODIAVPlayerController* target = GetController();
    dispatch_async(dispatch_get_main_queue(), ^{
      AVMediaSelectionGroup* group = [target groupForCharacteristic:characteristic];
      if (!group)
        return;
      AVMediaSelectionOption* option = nil;
      if (index >= 0 && index < static_cast<int>(group.options.count))
        option = group.options[index];
      [target.item selectMediaOption:option inMediaSelectionGroup:group];
    });
  }

  void ShowSubtitle()
  {
    int stream = -1;
    int file = -1;
    {
      std::unique_lock lock(optionsMutex);
      const int streams = static_cast<int>(subtitles.size());
      if (subtitleVisible && subtitleIndex >= streams)
        file = subtitleIndex - streams;
      else if (subtitleVisible)
        stream = subtitleIndex;
    }
    Select(AVMediaCharacteristicLegible, stream);
    subtitleFiles.FlushCues();
    if (stream >= 0)
      subtitleFiles.SelectCues();
    else
      subtitleFiles.Select(file);
    CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
    RedrawGUI();
  }

  void SeekTo(int64_t ms)
  {
    KODIAVPlayerController* target = GetController();
    dispatch_async(dispatch_get_main_queue(), ^{
      [target.player seekToTime:CMTimeMake(ms, 1000)];
    });
  }
};

CAVPlayerDarwin::CAVPlayerDarwin() : m_impl(std::make_shared<Impl>())
{
}

bool CAVPlayerDarwin::Handles(const CFileItem& item)
{
  return item.HasProperty("avplayer.drm");
}

std::shared_ptr<IPlatformPlayback> CAVPlayerDarwin::Create(const CFileItem& item)
{
  return Handles(item) ? std::make_shared<CAVPlayerDarwin>() : nullptr;
}

bool CAVPlayerDarwin::Open(const CFileItem& file, const CPlayerOptions& options)
{
  const auto config = KODI::DARWIN::FairPlayConfig::FromItem(file);
  if (!config)
  {
    CLog::Log(LOGERROR, "CAVPlayerDarwin: no FairPlay configuration on the item");
    return false;
  }

  const CURL url(file.GetDynPath());
  std::map<std::string, std::string> headers;
  url.GetProtocolOptions(headers);
  for (const char* property : {PROP_MANIFEST_HEADERS, PROP_STREAM_HEADERS})
  {
    for (const auto& [name, value] :
         KODI::DARWIN::ParseHeaderString(file.GetProperty(property).asString()))
      headers[name] = value;
  }

  // Playlists and segments go out as Safari, whatever the add-on's own requests use.
  NSMutableDictionary<NSString*, NSString*>* nsHeaders = [NSMutableDictionary dictionary];
  for (const auto& [name, value] : headers)
  {
    if (!StringUtils::EqualsNoCase(name, "User-Agent"))
      nsHeaders[@(name.c_str())] = @(value.c_str());
  }
  nsHeaders[@"User-Agent"] = @(KODI::DARWIN::FAIRPLAY_USER_AGENT);

  // The path as the add-on gave it, minus any "|headers" suffix. Rebuilding it through CURL
  // re-encodes the query, which breaks signed URLs such as Apple TV+'s.
  std::string path = file.GetDynPath();
  if (const size_t pipe = path.find('|'); pipe != std::string::npos)
    path.erase(pipe);
  NSURL* nsUrl = [NSURL URLWithString:@(path.c_str())];
  if (!nsUrl)
    nsUrl = [NSURL URLWithString:@(url.GetWithoutOptions().c_str())];
  if (!nsUrl)
  {
    CLog::Log(LOGERROR, "CAVPlayerDarwin: invalid URL");
    return false;
  }

  m_impl->path = file.GetDynPath();
  std::string key = "subtitle:1";
  for (int i = 1; file.HasProperty(key); key = StringUtils::Format("subtitle:{}", ++i))
    m_impl->subtitleFiles.Add(m_impl->path, file.GetProperty(key).asString());
  // A file is shown from the start when it is in the preferred subtitle language. Otherwise the
  // selection the system makes among the streams of the item stands.
  const KODI::LANGUAGE::CLanguage& language = KODI::LANGUAGE::CLanguage::GetInstance();
  const KODI::LANGUAGE::CLanguagePreference& preference = language.SubtitlePreference();
  const bool wanted = !preference.Is(KODI::LANGUAGE::CLanguagePreference::Kind::Off) &&
                      !preference.Is(KODI::LANGUAGE::CLanguagePreference::Kind::ForcedOnly);
  for (int i = 0; wanted && i < m_impl->subtitleFiles.Count(); ++i)
  {
    SubtitleStreamInfo info;
    m_impl->subtitleFiles.GetInfo(i, info);
    if (!info.language.Matches(language.Subtitle()))
      continue;
    {
      std::unique_lock lock(m_impl->optionsMutex);
      m_impl->subtitleIndex = static_cast<int>(m_impl->subtitles.size()) + i;
      m_impl->subtitleVisible = true;
    }
    break;
  }

  const auto impl = m_impl;
  const double startTime = options.starttime;
  const double startPercent = options.startpercent;
  const bool subtitlesOff = preference.Is(KODI::LANGUAGE::CLanguagePreference::Kind::Off);
  dispatch_async(dispatch_get_main_queue(), ^{
    if (impl->closed)
      return;
    KODIFairPlayKeySession* keySession = [[KODIFairPlayKeySession alloc] initWithConfig:*config];
    KODIAVPlayerController* controller = [[KODIAVPlayerController alloc] initWithURL:nsUrl
                                                                             headers:nsHeaders
                                                                          keySession:keySession];
    if (!controller)
    {
      impl->status = Status::FAILED;
      return;
    }
    __weak KODIAVPlayerController* weakController = controller;

    controller.onReady = ^{
      KODIAVPlayerController* ready = weakController;
      if (!ready || impl->closed)
        return;
      AVMediaSelectionGroup* audio = [ready groupForCharacteristic:AVMediaCharacteristicAudible];
      AVMediaSelectionGroup* subtitles =
          [ready groupForCharacteristic:AVMediaCharacteristicLegible];
      AVMediaSelection* selection = ready.item.currentMediaSelection;
      AVMediaSelectionOption* audioOption =
          audio ? [selection selectedMediaOptionInMediaSelectionGroup:audio] : nil;
      AVMediaSelectionOption* subtitleOption =
          subtitles ? [selection selectedMediaOptionInMediaSelectionGroup:subtitles] : nil;
      {
        std::unique_lock lock(impl->optionsMutex);
        const int file = impl->subtitleIndex - static_cast<int>(impl->subtitles.size());
        impl->audio = ToOptions(audio);
        impl->subtitles = ToOptions(subtitles);
        impl->audioIndex =
            audioOption ? static_cast<int>([audio.options indexOfObject:audioOption]) : -1;
        if (impl->subtitleVisible && file >= 0)
        {
          impl->subtitleIndex = static_cast<int>(impl->subtitles.size()) + file;
        }
        else
        {
          impl->subtitleIndex =
              subtitleOption ? static_cast<int>([subtitles.options indexOfObject:subtitleOption])
                             : -1;
          impl->subtitleVisible = !subtitlesOff && subtitleOption != nil;
        }
      }
      impl->ShowSubtitle();
      CDataCacheCore& cache = CServiceBroker::GetDataCacheCore();
      cache.SetVideoDecoderName("AVPlayer (FairPlay)", true);
      cache.SetAudioDecoderName("AVPlayer");
      impl->Update([ready publishStreamInfo]);
      const CMTime duration = ready.item.duration;
      if (CMTIME_IS_NUMERIC(duration))
        impl->totalTime = static_cast<int64_t>(CMTimeGetSeconds(duration) * 1000);
      const double start = startPercent > 0 ? impl->totalTime.load() * startPercent / 100000.0
                                            : startTime;
      if (start > 0)
        [ready.player seekToTime:CMTimeMakeWithSeconds(start, 1000)];
      [ready setRate:impl->paused ? 0.0f : 1.0f];
      impl->status = Status::READY;
    };
    controller.onCue = ^(double seconds, NSArray<NSAttributedString*>* strings) {
      impl->subtitleFiles.Cue(seconds, ToAss(strings));
    };
    controller.onCueFlush = ^{
      impl->subtitleFiles.FlushCues();
    };
    controller.onEnded = ^{
      impl->status = Status::ENDED;
    };
    controller.onFailed = ^(NSError* error) {
      if (impl->closed)
        return;
      CLog::Log(LOGERROR, "AVPlayer: playback failed ({})", static_cast<long>(error.code));
      const CLocalizeStrings& strings =
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      NSString* reason = error.localizedFailureReason ?: error.localizedDescription;
      // Errors of the key session carry no localized text.
      if ([error.domain isEqualToString:@"tv.kodi.fairplay"] || !reason)
        reason = @(strings.Get(40874).c_str());
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, strings.Get(40872),
                                            reason.UTF8String);
      impl->status = Status::FAILED;
    };
    controller.onTime = ^(int64_t current, int64_t total) {
      if (impl->closed)
        return;
      impl->time = current;
      impl->totalTime = total;
      impl->Update([weakController publishStreamInfo]);
    };

    impl->SetController(controller);
    [controller start];
  });
  return true;
}

void CAVPlayerDarwin::Close()
{
  const auto impl = m_impl;
  impl->closed = true;
  // Serialize with Open on the main queue. VideoPlayer may be joining its
  // worker from that same thread, so teardown cannot wait for the queue.
  dispatch_async(dispatch_get_main_queue(), ^{
    KODIAVPlayerController* controller = impl->GetController();
    [controller stop];
    impl->SetController(nil);
  });
}

IPlatformPlayback::State CAVPlayerDarwin::GetState() const
{
  return {m_impl->status.load(), m_impl->time.load(), m_impl->totalTime.load()};
}

void CAVPlayerDarwin::AddSubtitle(const std::string& strSubPath)
{
  const int file = m_impl->subtitleFiles.Add(m_impl->path, strSubPath);
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleIndex = static_cast<int>(m_impl->subtitles.size()) + file;
    m_impl->subtitleVisible = true;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::RenderOverlays()
{
  KODIAVPlayerController* controller = m_impl->GetController();
  if (m_impl->closed || !controller)
    return;
  const CGSize size = controller.item.presentationSize;
  m_impl->subtitleFiles.Render(CMTimeGetSeconds(controller.player.currentTime),
                               static_cast<float>(size.width), static_cast<float>(size.height));
  std::unique_lock lock(m_impl->optionsMutex);
  if (m_impl->subtitleVisible)
    RedrawGUILater();
}

void CAVPlayerDarwin::SetSpeed(float speed)
{
  const auto impl = m_impl;
  impl->paused = speed == 0.0f;
  dispatch_async(dispatch_get_main_queue(), ^{
    KODIAVPlayerController* controller = impl->GetController();
    if (!impl->closed && impl->status == Status::READY)
      [controller setRate:speed];
  });
}

void CAVPlayerDarwin::SeekTime(int64_t timeMs)
{
  m_impl->SeekTo(timeMs);
}

void CAVPlayerDarwin::SetMute(bool muted)
{
  const auto impl = m_impl;
  dispatch_async(dispatch_get_main_queue(), ^{
    KODIAVPlayerController* controller = impl->GetController();
    controller.player.muted = muted;
  });
}

void CAVPlayerDarwin::SetVolume(float volume)
{
  const auto impl = m_impl;
  dispatch_async(dispatch_get_main_queue(), ^{
    KODIAVPlayerController* controller = impl->GetController();
    controller.player.volume = volume;
  });
}

IPlatformPlayback::Tracks CAVPlayerDarwin::GetTracks() const
{
  std::unique_lock lock(m_impl->optionsMutex);
  Tracks tracks;
  tracks.audioIndex = m_impl->audioIndex;
  tracks.subtitleIndex = m_impl->subtitleIndex;
  tracks.subtitleVisible = m_impl->subtitleVisible;
  const auto& details = m_impl->details;
  if (details.width > 0 && details.height > 0)
  {
    auto& video = tracks.video.emplace_back();
    video.valid = true;
    video.codecName = details.videoCodec;
    video.width = details.width;
    video.height = details.height;
    video.videoAspectRatio = static_cast<float>(details.width) / details.height;
  }
  for (const auto& option : m_impl->audio)
  {
    auto& audio = tracks.audio.emplace_back();
    audio.valid = true;
    audio.name = option.name;
    audio.language = KODI::LANGUAGE::CLanguageTag::Parse(option.language);
    if (static_cast<int>(tracks.audio.size()) - 1 == tracks.audioIndex)
    {
      audio.codecName = details.audioCodec;
      audio.channels = details.channels;
      audio.samplerate = details.sampleRate;
      audio.bitspersample = details.bitsPerSample;
    }
  }
  for (const auto& option : m_impl->subtitles)
  {
    auto& subtitle = tracks.subtitles.emplace_back();
    subtitle.valid = true;
    subtitle.name = option.name;
    subtitle.language = KODI::LANGUAGE::CLanguageTag::Parse(option.language);
    subtitle.flags = static_cast<StreamFlags>(option.flags);
  }
  for (int i = 0; i < m_impl->subtitleFiles.Count(); ++i)
    m_impl->subtitleFiles.GetInfo(i, tracks.subtitles.emplace_back());
  return tracks;
}

void CAVPlayerDarwin::SetAudioStream(int iStream)
{
  {
    std::unique_lock lock(m_impl->optionsMutex);
    if (iStream < 0 || iStream >= static_cast<int>(m_impl->audio.size()))
      return;
    m_impl->audioIndex = iStream;
  }
  m_impl->Select(AVMediaCharacteristicAudible, iStream);
}

void CAVPlayerDarwin::SetSubtitle(int iStream)
{
  if (iStream < 0 || iStream >= static_cast<int>(GetTracks().subtitles.size()))
    return;
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleIndex = iStream;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::SetSubtitleVisible(bool bVisible)
{
  const bool any = !GetTracks().subtitles.empty();
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleVisible = bVisible;
    if (bVisible && m_impl->subtitleIndex < 0 && any)
      m_impl->subtitleIndex = 0;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::SetSubTitleDelay(float fValue)
{
  m_impl->subtitleFiles.SetDelay(fValue);
  // The item gives a cue when it is due, which is too late for one that is shown early
  const double advance = fValue > 0 ? static_cast<double>(fValue) + 1.0 : 0.0;
  const auto impl = m_impl;
  dispatch_async(dispatch_get_main_queue(), ^{
    KODIAVPlayerController* controller = impl->GetController();
    [controller setCueAdvance:advance];
  });
}

void CAVPlayerDarwin::SetSubtitleVerticalPosition(int value, bool save)
{
  m_impl->subtitleFiles.SetVerticalPosition(value, save);
}
