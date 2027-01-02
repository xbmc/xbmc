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
#include "dialogs/GUIDialogKaiToast.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "interfaces/AnnouncementManager.h"
#include "language/Language.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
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

void RunOnMain(dispatch_block_t block)
{
  if (NSThread.isMainThread)
    block();
  else
    dispatch_sync(dispatch_get_main_queue(), block);
}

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
  const float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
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
  std::atomic<bool> playing{false};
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

CAVPlayerDarwin::CAVPlayerDarwin(IPlayerCallback& callback)
  : CVideoPlayer(callback),
    m_impl(std::make_unique<Impl>())
{
}

CAVPlayerDarwin::~CAVPlayerDarwin()
{
  if (m_fairPlay)
    CloseFile();
}

bool CAVPlayerDarwin::Handles(const CFileItem& item)
{
  return KODI::DARWIN::FairPlayConfig::FromItem(item).has_value();
}

bool CAVPlayerDarwin::CanOpenInPlace(const CFileItem& item) const
{
  // Switching pipelines needs the outgoing player to stop before the next open.
  return m_fairPlay == Handles(item);
}

bool CAVPlayerDarwin::OpenFile(const CFileItem& file, const CPlayerOptions& options)
{
  if (m_fairPlay)
    CloseFile(true);

  const auto config = KODI::DARWIN::FairPlayConfig::FromItem(file);
  m_fairPlay = config.has_value();
  if (!config)
    return CVideoPlayer::OpenFile(file, options);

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

  Impl* impl = m_impl.get();
  IPlayerCallback* callback = &m_callback;
  const CFileItem item(file);
  const double startTime = options.starttime;

  RunOnMain(^{
    KODIFairPlayKeySession* keySession = [[KODIFairPlayKeySession alloc] initWithConfig:*config];
    KODIAVPlayerController* controller = [[KODIAVPlayerController alloc] initWithURL:nsUrl
                                                                             headers:nsHeaders
                                                                          keySession:keySession];
    __weak KODIAVPlayerController* weakController = controller;

    controller.onReady = ^{
      KODIAVPlayerController* ready = weakController;
      if (!ready)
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
          impl->subtitleVisible = subtitleOption != nil;
        }
      }
      impl->ShowSubtitle();
      CDataCacheCore& cache = CServiceBroker::GetDataCacheCore();
      cache.SetVideoDecoderName("AVPlayer (FairPlay)", true);
      cache.SetAudioDecoderName("AVPlayer");
      impl->Update([ready publishStreamInfo]);
      if (startTime > 0)
        [ready.player seekToTime:CMTimeMakeWithSeconds(startTime, 1000)];
      [ready setRate:1.0f];
      callback->OnAVStarted(item);
    };
    controller.onCue = ^(double seconds, NSArray<NSAttributedString*>* strings) {
      impl->subtitleFiles.Cue(seconds, ToAss(strings));
    };
    controller.onCueFlush = ^{
      impl->subtitleFiles.FlushCues();
    };
    controller.onEnded = ^{
      impl->playing = false;
      callback->OnPlayBackEnded();
    };
    controller.onFailed = ^(NSError* error) {
      CLog::Log(LOGERROR, "CAVPlayerDarwin: playback failed: {}",
                error ? error.description.UTF8String : "unknown error");
      // The error itself does not say which request failed; the item's error log does.
      KODIAVPlayerController* failed = weakController;
      for (AVPlayerItemErrorLogEvent* event in failed.item.errorLog.events)
      {
        NSURLComponents* uri = [NSURLComponents componentsWithString:event.URI ?: @""];
        uri.query = nil; // may carry tokens
        CLog::Log(LOGERROR, "CAVPlayerDarwin: request failed: {} {} {} ({})", event.errorStatusCode,
                  event.errorDomain.UTF8String ?: "", uri.string.UTF8String ?: "",
                  event.errorComment.UTF8String ?: "");
      }
      const CLocalizeStrings& strings =
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      NSString* reason = error.localizedFailureReason ?: error.localizedDescription;
      // Errors of the key session carry no localized text.
      if ([error.domain isEqualToString:@"tv.kodi.fairplay"] || !reason)
        reason = @(strings.Get(40874).c_str());
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, strings.Get(40872),
                                            reason.UTF8String);
      impl->playing = false;
      callback->OnPlayBackError();
    };
    controller.onTime = ^(int64_t current, int64_t total) {
      impl->time = current;
      impl->totalTime = total;
      CServiceBroker::GetDataCacheCore().SetPlayTimes(0, current, 0, total);
      impl->Update([weakController publishStreamInfo]);
    };

    impl->SetController(controller);
    [controller start];
  });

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
    m_impl->ShowSubtitle();
    break;
  }

  m_impl->playing = true;
  m_impl->paused = false;
  // The video is a layer of its own, so the GUI has to be drawn over it with a clear background.
  CServiceBroker::GetDataCacheCore().SetVideoRender(true);
  CServiceBroker::GetDataCacheCore().SetSpeed(1.0f, 1.0f);
  m_callback.OnPlayBackStarted(file);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
  return true;
}

bool CAVPlayerDarwin::CloseFile(bool reopen)
{
  if (!m_fairPlay)
    return CVideoPlayer::CloseFile(reopen);

  KODIAVPlayerController* controller = m_impl->GetController();
  if (!controller)
    return true;

  Impl* impl = m_impl.get();
  RunOnMain(^{
    [controller stop];
    impl->SetController(nil);
  });

  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->audio.clear();
    m_impl->subtitles.clear();
    m_impl->audioIndex = -1;
    m_impl->subtitleIndex = -1;
    m_impl->subtitleVisible = false;
    m_impl->details = {};
  }

  m_impl->subtitleFiles.Clear();
  CServiceBroker::GetDataCacheCore().Reset();
  // A stop reported for a replaced item is handled once the new item plays, and can stop it.
  if (m_impl->playing.exchange(false) && !reopen)
    m_callback.OnPlayBackStopped();
  return true;
}

void CAVPlayerDarwin::AddSubtitle(const std::string& strSubPath)
{
  if (!m_fairPlay)
    return CVideoPlayer::AddSubtitle(strSubPath);

  const int file = m_impl->subtitleFiles.Add(m_impl->path, strSubPath);
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleIndex = static_cast<int>(m_impl->subtitles.size()) + file;
    m_impl->subtitleVisible = true;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::Render(bool clear, uint32_t alpha, bool gui)
{
  if (!m_fairPlay)
    return CVideoPlayer::Render(clear, alpha, gui);

  KODIAVPlayerController* controller = m_impl->GetController();
  if (!gui || !m_impl->playing || !controller)
    return;
  const CGSize size = controller.item.presentationSize;
  m_impl->subtitleFiles.Render(CMTimeGetSeconds(controller.player.currentTime),
                               static_cast<float>(size.width), static_cast<float>(size.height));
  if (GetSubtitleVisible())
    RedrawGUILater();
}

bool CAVPlayerDarwin::IsPlaying() const
{
  if (!m_fairPlay)
    return CVideoPlayer::IsPlaying();

  return m_impl->playing;
}

void CAVPlayerDarwin::Pause()
{
  if (!m_fairPlay)
    return CVideoPlayer::Pause();

  SetSpeed(m_impl->paused ? 1.0f : 0.0f);
}

void CAVPlayerDarwin::SetSpeed(float speed)
{
  if (!m_fairPlay)
    return CVideoPlayer::SetSpeed(speed);

  KODIAVPlayerController* controller = m_impl->GetController();
  if (!controller)
    return;

  const bool wasPaused = m_impl->paused.exchange(speed == 0.0f);
  dispatch_async(dispatch_get_main_queue(), ^{
    [controller setRate:speed];
  });
  CServiceBroker::GetDataCacheCore().SetSpeed(1.0f, speed);

  if (speed == 0.0f && !wasPaused)
    m_callback.OnPlayBackPaused();
  else if (speed != 0.0f && wasPaused)
    m_callback.OnPlayBackResumed();
}

void CAVPlayerDarwin::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  if (!m_fairPlay)
    return CVideoPlayer::Seek(bPlus, bLargeStep, bChapterOverride);

  const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  int seconds;
  if (bLargeStep)
    seconds = bPlus ? advancedSettings->m_videoTimeSeekForwardBig
                    : advancedSettings->m_videoTimeSeekBackwardBig;
  else
    seconds = bPlus ? advancedSettings->m_videoTimeSeekForward
                    : advancedSettings->m_videoTimeSeekBackward;
  SeekTimeRelative(static_cast<int64_t>(seconds) * 1000);
}

void CAVPlayerDarwin::SeekPercentage(float fPercent)
{
  if (!m_fairPlay)
    return CVideoPlayer::SeekPercentage(fPercent);

  SeekTime(static_cast<int64_t>(m_impl->totalTime * static_cast<double>(fPercent) / 100.0));
}

void CAVPlayerDarwin::SeekTime(int64_t iTime)
{
  if (!m_fairPlay)
    return CVideoPlayer::SeekTime(iTime);

  if (!m_impl->GetController())
    return;

  const int64_t offset = iTime - m_impl->time;
  m_impl->SeekTo(iTime);
  m_impl->time = iTime;
  CServiceBroker::GetDataCacheCore().SeekFinished(offset);
  m_callback.OnPlayBackSeek(iTime, offset);
}

bool CAVPlayerDarwin::SeekTimeRelative(int64_t iTime)
{
  if (!m_fairPlay)
    return CVideoPlayer::SeekTimeRelative(iTime);

  SeekTime(std::max<int64_t>(0, m_impl->time + iTime));
  return true;
}

void CAVPlayerDarwin::SetMute(bool bOnOff)
{
  KODIAVPlayerController* controller = m_impl->GetController();
  dispatch_async(dispatch_get_main_queue(), ^{
    controller.player.muted = bOnOff;
  });
}

void CAVPlayerDarwin::SetVolume(float volume)
{
  KODIAVPlayerController* controller = m_impl->GetController();
  dispatch_async(dispatch_get_main_queue(), ^{
    controller.player.volume = volume;
  });
}

int CAVPlayerDarwin::GetAudioStreamCount() const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetAudioStreamCount();

  std::unique_lock lock(m_impl->optionsMutex);
  return static_cast<int>(m_impl->audio.size());
}

int CAVPlayerDarwin::GetAudioStream()
{
  if (!m_fairPlay)
    return CVideoPlayer::GetAudioStream();

  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->audioIndex;
}

void CAVPlayerDarwin::SetAudioStream(int iStream)
{
  if (!m_fairPlay)
    return CVideoPlayer::SetAudioStream(iStream);

  {
    std::unique_lock lock(m_impl->optionsMutex);
    if (iStream < 0 || iStream >= static_cast<int>(m_impl->audio.size()))
      return;
    m_impl->audioIndex = iStream;
  }
  m_impl->Select(AVMediaCharacteristicAudible, iStream);
}

void CAVPlayerDarwin::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetAudioStreamInfo(index, info);

  std::unique_lock lock(m_impl->optionsMutex);
  if (index == CURRENT_STREAM)
    index = m_impl->audioIndex;
  if (index < 0 || index >= static_cast<int>(m_impl->audio.size()))
    return;
  info.valid = true;
  info.name = m_impl->audio[index].name;
  info.language = KODI::LANGUAGE::CLanguageTag::Parse(m_impl->audio[index].language);
  // The item reports the format of the playing rendition only.
  if (index == m_impl->audioIndex)
  {
    info.codecName = m_impl->details.audioCodec;
    info.channels = m_impl->details.channels;
    info.samplerate = m_impl->details.sampleRate;
    info.bitspersample = m_impl->details.bitsPerSample;
  }
}

int CAVPlayerDarwin::GetVideoStream() const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetVideoStream();

  return GetVideoStreamCount() > 0 ? 0 : -1;
}

int CAVPlayerDarwin::GetVideoStreamCount() const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetVideoStreamCount();

  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->details.width > 0 ? 1 : 0;
}

void CAVPlayerDarwin::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetVideoStreamInfo(streamId, info);

  std::unique_lock lock(m_impl->optionsMutex);
  const StreamDetails& details = m_impl->details;
  if (details.width <= 0 || details.height <= 0)
    return;
  info.valid = true;
  info.codecName = details.videoCodec;
  info.width = details.width;
  info.height = details.height;
  info.videoAspectRatio = static_cast<float>(details.width) / details.height;
}

int CAVPlayerDarwin::GetSubtitleCount() const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetSubtitleCount();

  std::unique_lock lock(m_impl->optionsMutex);
  return static_cast<int>(m_impl->subtitles.size()) + m_impl->subtitleFiles.Count();
}

int CAVPlayerDarwin::GetSubtitle()
{
  if (!m_fairPlay)
    return CVideoPlayer::GetSubtitle();

  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->subtitleIndex;
}

void CAVPlayerDarwin::SetSubtitle(int iStream)
{
  if (!m_fairPlay)
    return CVideoPlayer::SetSubtitle(iStream);

  if (iStream < 0 || iStream >= GetSubtitleCount())
    return;
  {
    std::unique_lock lock(m_impl->optionsMutex);
    m_impl->subtitleIndex = iStream;
  }
  m_impl->ShowSubtitle();
}

void CAVPlayerDarwin::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetSubtitleStreamInfo(index, info);

  std::unique_lock lock(m_impl->optionsMutex);
  if (index == CURRENT_STREAM)
    index = m_impl->subtitleIndex;
  const int streams = static_cast<int>(m_impl->subtitles.size());
  if (index >= streams)
  {
    m_impl->subtitleFiles.GetInfo(index - streams, info);
    return;
  }
  if (index < 0)
    return;
  info.valid = true;
  info.name = m_impl->subtitles[index].name;
  info.language = KODI::LANGUAGE::CLanguageTag::Parse(m_impl->subtitles[index].language);
  info.flags = static_cast<StreamFlags>(m_impl->subtitles[index].flags);
}

bool CAVPlayerDarwin::GetSubtitleVisible() const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetSubtitleVisible();

  std::unique_lock lock(m_impl->optionsMutex);
  return m_impl->subtitleVisible;
}

void CAVPlayerDarwin::SetSubtitleVisible(bool bVisible)
{
  if (!m_fairPlay)
    return CVideoPlayer::SetSubtitleVisible(bVisible);

  const bool any = GetSubtitleCount() > 0;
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
  if (!m_fairPlay)
    return CVideoPlayer::SetSubTitleDelay(fValue);

  m_impl->subtitleFiles.SetDelay(fValue);
  // The item gives a cue when it is due, which is too late for one that is shown early
  const double advance = fValue > 0 ? static_cast<double>(fValue) + 1.0 : 0.0;
  KODIAVPlayerController* controller = m_impl->GetController();
  dispatch_async(dispatch_get_main_queue(), ^{
    [controller setCueAdvance:advance];
  });
}

float CAVPlayerDarwin::GetSubTitleDelay()
{
  if (!m_fairPlay)
    return CVideoPlayer::GetSubTitleDelay();

  return m_impl->subtitleFiles.GetDelay();
}

void CAVPlayerDarwin::SetSubtitleVerticalPosition(int value, bool save)
{
  if (!m_fairPlay)
    return CVideoPlayer::SetSubtitleVerticalPosition(value, save);

  m_impl->subtitleFiles.SetVerticalPosition(value, save);
}

CVideoSettings CAVPlayerDarwin::GetVideoSettings() const
{
  if (!m_fairPlay)
    return CVideoPlayer::GetVideoSettings();

  CVideoSettings settings;
  settings.m_SubtitleDelay = m_impl->subtitleFiles.GetDelay();
  settings.m_SubtitleOn = GetSubtitleVisible();
  return settings;
}

bool CAVPlayerDarwin::OnAction(const CAction& action)
{
  if (!m_fairPlay)
    return CVideoPlayer::OnAction(action);

  switch (action.GetID())
  {
    case ACTION_PLAYER_PROCESS_INFO:
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::ProcessInfo{}});
      return true;
    default:
      return false;
  }
}
