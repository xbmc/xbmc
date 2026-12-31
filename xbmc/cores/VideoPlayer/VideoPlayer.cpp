/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayer.h"

#include "DVDCodecs/DVDCodecUtils.h"
#include "DVDDemuxers/DVDDemux.h"
#include "DVDDemuxers/DVDDemuxCC.h"
#include "DVDDemuxers/DVDDemuxFFmpeg.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDDemuxers/DVDDemuxVobsub.h"
#include "DVDDemuxers/DVDFactoryDemuxer.h"
#include "DVDInputStreams/DVDFactoryInputStream.h"
#include "DVDInputStreams/DVDInputStream.h"
#include "network/NetworkFileItemClassify.h"
#if defined(HAVE_LIBBLURAY)
#include "DVDInputStreams/DVDInputStreamBluray.h"
#endif
#include "DVDInputStreams/DVDInputStreamNavigator.h"
#include "DVDInputStreams/InputStreamPVRBase.h"
#include "DVDMessage.h"
#include "FileItem.h"
#include "LiveGeometryMonitor.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "VideoPlayerAudio.h"
#include "VideoPlayerRadioRDS.h"
#include "VideoPlayerVideo.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "cores/DataCacheCore.h"
#include "cores/EdlEdit.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/Interface/InputStreamConstants.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/StereoscopicsManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobQueue.h"
#include "language/Language.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SingleLock.h"
#include "utils/FontUtils.h"
#include "utils/ItemProperties.h"
#include "utils/StreamDetails.h"
#include "utils/StreamUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/Bookmark.h"
#include "video/VideoInfoTag.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <string_view>
#include <utility>

using namespace KODI;
using namespace KODI::LANGUAGE;
using namespace std::chrono_literals;

//------------------------------------------------------------------------------
// selection streams
//------------------------------------------------------------------------------

#define PREDICATE_RETURN(lh, rh) \
  do { \
    if((lh) != (rh)) \
      return (lh) > (rh); \
  } while(0)

namespace
{
// longer than a demuxer takes to hand over data it already has
// CDVDDemuxClient's retry cap must stay at most half of this
constexpr auto EMPTY_PACKET_GRACE = 1ms;
// same as the idle sleep on full queues
constexpr auto EMPTY_PACKET_MAX_SLEEP = 10ms;
// sleep 1/N of the run so far, at least 1 ms, so a long read is picked up about 1/N late
constexpr int EMPTY_PACKET_SLEEP_DIVISOR = 8;

bool IsKnownLanguage(const CLanguageTag& language)
{
  return !language.IsUndetermined();
}

//! A Blu-ray opened on one of its playlists, not its menu, names the title it plays. So does a
//! playlist file opened directly, which CDVDInputStreamBluray plays as that title.
bool IsBlurayPlaylist(const std::string& path)
{
  return (URIUtils::IsBlurayPath(path) && !URIUtils::IsBlurayMenuPath(path)) ||
         URIUtils::HasExtension(path, ".mpls");
}
} // unnamed namespace

/*!
 * \brief Decides whether a (subtitle) SelectionStream can match the user settings, and so is
 * relevant: operator() returns false for a relevant subtitle.
 */
class PredicateSubtitleFilter
{
private:
  // Played audio language,
  // may differ from the language setting if the movie does not provide it the desired language
  CLanguageTag m_playedAudioLang;
  CLanguageTag m_subLang;
  bool m_isPrefOriginal;
  bool m_isPrefForced;
  bool m_isPrefHearingImp;
  bool m_isSubNone;
  bool m_hideSameAudioLang;
  int m_subStream;

public:
  /*!
   * \brief Read the subtitle settings once, for the audio language actually playing.
   * \param[in] playedAudioLang The language actually playing, which may differ from the language
   *            setting where the movie does not carry the desired one.
   * \param[in] subStream The subtitle stream currently selected
   */
  explicit PredicateSubtitleFilter(const CLanguageTag& playedAudioLang, int subStream)
    : m_playedAudioLang(playedAudioLang),
      m_subStream(subStream)
  {
    auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

    // None, original and forced only name no language, so they are asked of the preference
    const CLanguagePreference& preference{CLanguage::GetInstance().SubtitlePreference()};

    m_isSubNone = preference.Is(CLanguagePreference::Kind::Off);
    m_isPrefOriginal = preference.Is(CLanguagePreference::Kind::Original);
    m_isPrefForced = preference.Is(CLanguagePreference::Kind::ForcedOnly);
    m_isPrefHearingImp = settings->GetBool(CSettings::SETTING_ACCESSIBILITY_SUBHEARING);
    // The setting keeps its value while disabled for none and forced_only
    m_hideSameAudioLang = !m_isSubNone && !m_isPrefForced &&
                          settings->GetBool(CSettings::SETTING_SUBTITLES_HIDESAMEAUDIOLANGUAGE);

    // The subtitle setting, falling back to the audio setting where it names no language. Where
    // neither does, the language actually playing answers it better than the interface language,
    // and it is not a setting, so it is supplied here rather than by CLanguage
    m_subLang = CLanguage::GetInstance().Subtitle(false);
    if (m_subLang.IsUndetermined())
      m_subLang = m_playedAudioLang;

    // Dont allow "forced" setting to be combined with "impaired" setting
    if (m_isPrefHearingImp && m_isPrefForced)
      m_isPrefForced = false;
  };

  // Whether a stream is in the language the settings ask for
  bool MatchesSubtitleLanguage(const CLanguageTag& language) const
  {
    return language.Matches(m_subLang);
  }

  // Whether a stream is in the language of the audio being played. Both languages must be
  // declared, a stream that states none is never assumed to match.
  bool MatchesPlayedAudioLanguage(const CLanguageTag& language) const
  {
    return IsKnownLanguage(m_playedAudioLang) && IsKnownLanguage(language) &&
           language.Matches(m_playedAudioLang);
  }

  // Whether a stream is a forced one that takes the place of the subtitles hidden for being
  // in the audio language, which is also the language the settings ask for
  bool IsForcedForHiddenAudioLanguage(const SelectionStream& ss) const
  {
    return m_hideSameAudioLang && (ss.flags & FLAG_FORCED) &&
           MatchesPlayedAudioLanguage(ss.language) && MatchesSubtitleLanguage(ss.language);
  }

  bool HidesSameAudioLanguage() const { return m_hideSameAudioLang; }
  // Whether the subtitle language setting is "original"
  bool IsPreferredOriginal() const { return m_isPrefOriginal; }
  // Whether the subtitle language setting is "forced_only"
  bool IsPreferredForced() const { return m_isPrefForced; }
  bool IsPreferredHearingImpaired() const { return m_isPrefHearingImp; }

  bool operator()(const SelectionStream& ss) const
  {
    if (ss.type_index == m_subStream)
      return false;

    if (m_isSubNone)
      return true;

    const bool isExternal = STREAM_SOURCE_MASK(ss.source) == STREAM_SOURCE_DEMUX_SUB ||
                            STREAM_SOURCE_MASK(ss.source) == STREAM_SOURCE_TEXT;
    const bool isCC = STREAM_SOURCE_MASK(ss.source) == STREAM_SOURCE_VIDEOMUX;

    // External subtitles with unknown language always allow it
    if (isExternal && !IsKnownLanguage(ss.language))
    {
      return false;
    }

    const bool isSameSubLang = MatchesSubtitleLanguage(ss.language);

    // The user does not want to read subtitles in a language they are already listening to.
    // Forced subtitles take their place, as they usually only translate foreign language parts.
    if (IsForcedForHiddenAudioLanguage(ss))
      return false;

    if (m_hideSameAudioLang && (ss.flags & FLAG_FORCED) == 0 &&
        MatchesPlayedAudioLanguage(ss.language))
    {
      return true;
    }

    if (m_isPrefHearingImp)
    {
      const int checkFlags = FLAG_ORIGINAL | FLAG_HEARING_IMPAIRED;
      if ((ss.flags & checkFlags) == checkFlags)
        return false;

      // to consider CC streams may not have the language code
      if ((ss.flags & StreamFlags::FLAG_HEARING_IMPAIRED) &&
          (isSameSubLang || (isCC && !IsKnownLanguage(ss.language))))
      {
        return false;
      }
      // fallback to regular subtitles
      if (isSameSubLang && (ss.flags & FLAG_FORCED) == 0)
        return false;

      return true;
    }

    if (m_isPrefOriginal)
    {
      if ((ss.flags & FLAG_ORIGINAL))
        return false;
    }
    else if (m_isPrefForced)
    {
      if ((ss.flags & StreamFlags::FLAG_FORCED) && isSameSubLang)
        return false;
      else
        return true;
    }

    // can fall here only when "forced" and "impaired" are disabled,
    // it always enable subs if language is unknown for external and CC
    if ((isSameSubLang || (isCC && !IsKnownLanguage(ss.language))) &&
        (ss.flags & FLAG_FORCED) == 0 && (ss.flags & FLAG_HEARING_IMPAIRED) == 0)
    {
      return false;
    }

    return true;
  }
};

class PredicateAudioFilter
{
private:
  int currentAudioStream;
  StreamUtils::AudioPreferences preferences;

public:
  explicit PredicateAudioFilter(int audioStream, bool preferStereo)
    : currentAudioStream(audioStream),
      preferences(StreamUtils::AudioPreferences::Current())
  {
    // Follows from the audio output layout rather than a setting
    preferences.preferStereo = preferStereo;
  };
  bool operator()(const SelectionStream& lh, const SelectionStream& rh)
  {
    // A stream remembered from a previous watch outranks everything
    PREDICATE_RETURN(lh.type_index == currentAudioStream
                     , rh.type_index == currentAudioStream);

    // Everything below this is shared with the library
    return StreamUtils::CompareAudioPreference({.language = lh.language,
                                                .codec = lh.codec,
                                                .channels = lh.channels,
                                                .flags = lh.flags},
                                               {.language = rh.language,
                                                .codec = rh.codec,
                                                .channels = rh.channels,
                                                .flags = rh.flags},
                                               preferences) > 0;
  };
};

/*!
 * \brief The class' operator() decides if the given (subtitle) SelectionStream lh is 'better than'
 *        the given (subtitle) SelectionStream rh.
 *        If lh is 'better than' rh the return value is true, false otherwise.
 *        The priority sequence is exactly as shown by the code sequence of the operator() method.
 *
 *        NOTE: There is no "default" setting for subtitles, as there is for audio (media default),
 *              so the default flag will give a priority over another only when two streams
 *              have same properties (e.g. same language with a same flag, but a different codec, author, etc...).
 */
class PredicateSubtitlePriority
{
private:
  // Holds the resolved settings this predicate ranks by, and decides whether a stream is
  // relevant at all
  PredicateSubtitleFilter m_filter;
  int m_subStream;

public:
  explicit PredicateSubtitlePriority(const CLanguageTag& playedAudioLang, int stream)
    : m_filter(playedAudioLang, stream),
      m_subStream(stream)
  {
  }

  // Check if a stream can match the user settings
  bool relevant(const SelectionStream& ss) const { return !m_filter(ss); }

  bool operator()(const SelectionStream& lh, const SelectionStream& rh) const
  {
    PREDICATE_RETURN(lh.type_index == m_subStream, rh.type_index == m_subStream);

    const bool isLexternal = STREAM_SOURCE_MASK(lh.source) == STREAM_SOURCE_DEMUX_SUB ||
                             STREAM_SOURCE_MASK(lh.source) == STREAM_SOURCE_TEXT;
    const bool isRexternal = STREAM_SOURCE_MASK(rh.source) == STREAM_SOURCE_DEMUX_SUB ||
                             STREAM_SOURCE_MASK(rh.source) == STREAM_SOURCE_TEXT;

    if (m_filter.HidesSameAudioLanguage())
    {
      // External subtitles stay ahead of the forced ones only when they are shown, as those in
      // the audio language are hidden as well
      PREDICATE_RETURN(isLexternal && relevant(lh), isRexternal && relevant(rh));
      PREDICATE_RETURN(m_filter.IsForcedForHiddenAudioLanguage(lh),
                       m_filter.IsForcedForHiddenAudioLanguage(rh));
    }

    // prefer external subs (note that this prevents any fallback to internal subs)
    PREDICATE_RETURN(isLexternal, isRexternal);

    const bool isLSameSubLang = m_filter.MatchesSubtitleLanguage(lh.language);
    const bool isRSameSubLang = m_filter.MatchesSubtitleLanguage(rh.language);

    // "is included" is used to not consider forced and impaired
    const bool isLincluded =
        (lh.flags & FLAG_FORCED) == 0 && (lh.flags & FLAG_HEARING_IMPAIRED) == 0;
    const bool isRincluded =
        (rh.flags & FLAG_FORCED) == 0 && (rh.flags & FLAG_HEARING_IMPAIRED) == 0;

    if (m_filter.IsPreferredHearingImpaired())
    {
      if (m_filter.IsPreferredOriginal())
      {
        int checkFlags = FLAG_ORIGINAL | FLAG_HEARING_IMPAIRED | FLAG_DEFAULT;
        PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags,
                         (rh.flags & checkFlags) == checkFlags);

        checkFlags = FLAG_ORIGINAL | FLAG_HEARING_IMPAIRED;
        PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags,
                         (rh.flags & checkFlags) == checkFlags);
      }

      int checkFlags = FLAG_HEARING_IMPAIRED | FLAG_DEFAULT;
      PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       (rh.flags & checkFlags) == checkFlags && isRSameSubLang);

      checkFlags = FLAG_HEARING_IMPAIRED;
      PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       (rh.flags & checkFlags) == checkFlags && isRSameSubLang);
    }

    if (m_filter.IsPreferredOriginal())
    {
      // try find original (default) in audio language
      const int checkFlags = FLAG_ORIGINAL | FLAG_DEFAULT;
      PREDICATE_RETURN(isLincluded && (lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       isRincluded && (rh.flags & checkFlags) == checkFlags && isRSameSubLang);

      // try find original in audio language
      PREDICATE_RETURN(isLincluded && (lh.flags & FLAG_ORIGINAL) && isLSameSubLang,
                       isRincluded && (rh.flags & FLAG_ORIGINAL) && isRSameSubLang);

      // try find original (default) with any language
      PREDICATE_RETURN(isLincluded && (lh.flags & checkFlags) == checkFlags,
                       isRincluded && (rh.flags & checkFlags) == checkFlags);

      // try find original with any language
      PREDICATE_RETURN(isLincluded && (lh.flags & FLAG_ORIGINAL),
                       isRincluded && (rh.flags & FLAG_ORIGINAL));
    }
    else if (m_filter.IsPreferredForced())
    {
      const int checkFlags = FLAG_FORCED | FLAG_DEFAULT;
      PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       (rh.flags & checkFlags) == checkFlags && isRSameSubLang);

      PREDICATE_RETURN((lh.flags & FLAG_FORCED) && isLSameSubLang,
                       (rh.flags & FLAG_FORCED) && isRSameSubLang);

      // dont return false here, allow you to fallback on regular sub
      // its just listitem pre-selection courtesy, in any case the sub will be not enabled
    }

    // try find regular (default)
    PREDICATE_RETURN(isLincluded && lh.flags & FLAG_DEFAULT && isLSameSubLang,
                     isRincluded && rh.flags & FLAG_DEFAULT && isRSameSubLang);
    // try find regular
    PREDICATE_RETURN(isLincluded && isLSameSubLang, isRincluded && isRSameSubLang);

    // if all previous conditions do not match, allow fallback to "unknown" language
    if (!m_filter.IsPreferredForced())
    {
      PREDICATE_RETURN(isLincluded && !IsKnownLanguage(lh.language),
                       isRincluded && !IsKnownLanguage(rh.language));
    }

    return false;
  }
};

class PredicateVideoFilter
{
private:
  int currentVideoStream;
public:
  explicit PredicateVideoFilter(int videoStream) : currentVideoStream(videoStream)
  {
  };
  bool operator()(const SelectionStream& lh, const SelectionStream& rh)
  {
    PREDICATE_RETURN(lh.type_index == currentVideoStream,
                     rh.type_index == currentVideoStream);

    PREDICATE_RETURN(lh.flags & StreamFlags::FLAG_DEFAULT,
                     rh.flags & StreamFlags::FLAG_DEFAULT);
    return false;
  }
};

void CSelectionStreams::Clear(StreamType type, StreamSource source)
{
  auto new_end = std::remove_if(m_Streams.begin(), m_Streams.end(),
                                [type, source](const SelectionStream& stream)
                                {
                                  return (type == StreamType::NONE || stream.type == type) &&
                                         (source == 0 || stream.source == source);
                                });
  m_Streams.erase(new_end, m_Streams.end());
}

SelectionStream& CSelectionStreams::Get(StreamType type, int index)
{
  return const_cast<SelectionStream&>(std::as_const(*this).Get(type, index));
}

const SelectionStream& CSelectionStreams::Get(StreamType type, int index) const
{
  int count = -1;
  for (size_t i = 0; i < m_Streams.size(); ++i)
  {
    if (m_Streams[i].type != type)
      continue;
    count++;
    if (count == index)
      return m_Streams[i];
  }
  return m_invalid;
}

std::vector<SelectionStream> CSelectionStreams::Get(StreamType type)
{
  std::vector<SelectionStream> streams;
  std::ranges::copy_if(m_Streams, std::back_inserter(streams),
                       [type](const SelectionStream& stream) { return stream.type == type; });
  return streams;
}

bool CSelectionStreams::Get(StreamType type, StreamFlags flag, SelectionStream& out)
{
  for(size_t i=0;i<m_Streams.size();i++)
  {
    if(m_Streams[i].type != type)
      continue;
    if((m_Streams[i].flags & flag) != flag)
      continue;
    out = m_Streams[i];
    return true;
  }
  return false;
}

bool CSelectionStreams::Contains(StreamType type, int source, int64_t demuxerId, int id) const
{
  if (id < 0)
    return false;

  return std::any_of(m_Streams.cbegin(), m_Streams.cend(),
                     [type, source, demuxerId, id](const SelectionStream& stream)
                     {
                       return stream.type == type && stream.source == source &&
                              stream.demuxerId == demuxerId && stream.id == id;
                     });
}

int CSelectionStreams::TypeIndexOf(StreamType type, int source, int64_t demuxerId, int id) const
{
  if (id < 0)
    return -1;

  auto it = std::find_if(m_Streams.begin(), m_Streams.end(),
    [&](const SelectionStream& stream) {return stream.type == type
    && stream.source == source && stream.id == id
    && stream.demuxerId == demuxerId;});

  if (it != m_Streams.end())
    return it->type_index;
  else
    return -1;
}

int CSelectionStreams::Source(StreamSource source, const std::string& filename)
{
  int index = source - 1;
  for (size_t i=0; i<m_Streams.size(); i++)
  {
    SelectionStream &s = m_Streams[i];
    if (STREAM_SOURCE_MASK(s.source) != source)
      continue;
    // if it already exists, return same
    if (s.filename == filename)
      return s.source;
    if (index < s.source)
      index = s.source;
  }
  // return next index
  return index + 1;
}

void CSelectionStreams::Update(SelectionStream& s)
{
  int index = TypeIndexOf(s.type, s.source, s.demuxerId, s.id);
  if(index >= 0)
  {
    SelectionStream& o = Get(s.type, index);
    s.type_index = o.type_index;
    o = s;
  }
  else
  {
    s.type_index = CountType(s.type);
    m_Streams.push_back(s);
  }
}

void CSelectionStreams::Update(const std::shared_ptr<CDVDInputStream>& input,
                               CDVDDemux* demuxer,
                               const std::string& filename2)
{
  if(input && input->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    std::shared_ptr<CDVDInputStreamNavigator> nav = std::static_pointer_cast<CDVDInputStreamNavigator>(input);
    std::string filename = nav->GetFileName();
    int source = Source(STREAM_SOURCE_NAV, filename);

    std::vector<CDemuxStream*> demuxStreams;
    if (demuxer)
      demuxStreams = demuxer->GetStreams();

    int count;
    count = nav->GetAudioStreamCount();
    for(int i=0;i<count;i++)
    {
      const auto stream =
          std::find_if(demuxStreams.begin(), demuxStreams.end(), [i](const auto& strm)
                       { return strm->type == StreamType::AUDIO && strm->dvdNavId == i; });
      const CDemuxStreamAudio* aStream =
          (stream != demuxStreams.end()) ? static_cast<CDemuxStreamAudio*>(*stream) : nullptr;

      SelectionStream s;
      s.source   = source;
      s.type = StreamType::AUDIO;
      s.id       = i;
      s.flags    = StreamFlags::FLAG_NONE;
      s.filename = filename;

      AudioStreamInfo info = nav->GetAudioStreamInfo(i);
      s.name     = info.name;
      s.codec    = info.codecName;
      // additional/more reliable info from ffmpeg than IFO nav data
      if (aStream)
      {
        s.codecDesc = aStream->GetStreamType();
        s.channels = aStream->iChannels;
        s.bitrate = aStream->iBitRate;
      }
      else
      {
        s.codecDesc = info.codecDesc;
        s.channels = info.channels;
      }
      s.language = info.language;
      s.flags = info.flags;
      Update(s);
    }

    count = nav->GetSubTitleStreamCount();
    for(int i=0;i<count;i++)
    {
      SelectionStream s;
      s.source   = source;
      s.type = StreamType::SUBTITLE;
      s.id       = i;
      s.filename = filename;
      s.channels = 0;

      SubtitleStreamInfo info = nav->GetSubtitleStreamInfo(i);
      s.name     = info.name;
      s.codec = info.codecName;
      s.codecDesc = info.codecDesc;
      s.flags = info.flags;
      s.language = info.language;
      Update(s);
    }

    VideoStreamInfo info = nav->GetVideoStreamInfo();
    for (int i = 1; i <= info.angles; i++)
    {
      SelectionStream s;
      s.source = source;
      s.type = StreamType::VIDEO;
      s.id = i;
      s.flags = StreamFlags::FLAG_NONE;
      s.filename = filename;
      s.channels = 0;
      s.aspect_ratio = info.videoAspectRatio;
      s.width = info.width;
      s.height = info.height;
      s.codec = info.codecName;
      s.name = StringUtils::Format(
          "{} {}", CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(38032), i);
      Update(s);
    }
  }
  else if(demuxer)
  {
    std::string filename = demuxer->GetFileName();
    int source;
    if(input) /* hack to know this is sub decoder */
      source = Source(STREAM_SOURCE_DEMUX, filename);
    else if (!filename2.empty())
      source = Source(STREAM_SOURCE_DEMUX_SUB, filename);
    else
      source = Source(STREAM_SOURCE_VIDEOMUX, filename);

    for (auto stream : demuxer->GetStreams())
    {
      /* skip streams with no type */
      if (stream->type == StreamType::NONE)
        continue;
      /* make sure stream is marked with right source */
      stream->source = source;

      SelectionStream s;
      s.source   = source;
      s.type     = stream->type;
      s.id       = stream->uniqueId;
      s.demuxerId = stream->demuxerId;
      s.language = stream->language;
      s.flags    = stream->flags;
      s.filename = demuxer->GetFileName();
      s.filename2 = filename2;
      s.name = stream->GetStreamName();
      s.codec    = demuxer->GetStreamCodecName(stream->demuxerId, stream->uniqueId);
      s.codecId = stream->codec;
      s.profile = stream->profile;
      s.channels = 0; // Default to 0. Overwrite if STREAM_AUDIO below.
      if (stream->type == StreamType::VIDEO)
      {
        CDemuxStreamVideo* vstream = static_cast<CDemuxStreamVideo*>(stream);
        s.width = vstream->iWidth;
        s.height = vstream->iHeight;
        s.aspect_ratio = vstream->fAspect;
        s.orientation = vstream->iOrientation;
        s.stereo_mode = vstream->stereo_mode;
        s.bitrate = vstream->iBitRate;
        s.hdrType = vstream->hdr_type;
        s.dovi = vstream->dovi;
        s.fpsRate = static_cast<uint32_t>(vstream->iFpsRate);
        s.fpsScale = static_cast<uint32_t>(vstream->iFpsScale);
      }
      if (stream->type == StreamType::AUDIO)
      {
        s.codecDesc = static_cast<CDemuxStreamAudio*>(stream)->GetStreamType();
        s.channels = static_cast<CDemuxStreamAudio*>(stream)->iChannels;
        s.bitrate = static_cast<CDemuxStreamAudio*>(stream)->iBitRate;
      }
      if (stream->type == StreamType::SUBTITLE)
      {
        s.codecDesc = static_cast<CDemuxStreamSubtitle*>(stream)->GetStreamType();
      }
      Update(s);
    }
  }
  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
}

void CSelectionStreams::Update(const std::shared_ptr<CDVDInputStream>& input, CDVDDemux* demuxer)
{
  Update(input, demuxer, "");
}

int CSelectionStreams::CountTypeOfSource(StreamType type, StreamSource source) const
{
  return std::count_if(m_Streams.begin(), m_Streams.end(),
    [&](const SelectionStream& stream) {return (stream.type == type) && (stream.source == source);});
}

bool CSelectionStreams::Matches(StreamType type,
                                StreamSource source,
                                const std::vector<CDemuxStream*>& streams) const
{
  // Stream ids are unique, so equal counts and each stream found mean the same streams
  const auto contains = [&](const CDemuxStream* stream)
  { return Contains(type, source, stream->demuxerId, stream->uniqueId); };
  return std::cmp_equal(streams.size(), CountTypeOfSource(type, source)) &&
         std::ranges::all_of(streams, contains);
}

int CSelectionStreams::CountType(StreamType type) const
{
  return std::count_if(m_Streams.begin(), m_Streams.end(),
                       [&](const SelectionStream& stream) { return stream.type == type; });
}

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

void CVideoPlayer::CreatePlayers()
{
  if (m_players_created)
    return;

  m_VideoPlayerVideo =
      std::make_unique<CVideoPlayerVideo>(&m_clock, &m_overlayContainer, m_messenger,
                                          m_renderManager, *m_processInfo, m_messageQueueTimeSize);
  m_VideoPlayerAudio = std::make_unique<CVideoPlayerAudio>(&m_clock, m_messenger, *m_processInfo,
                                                           m_messageQueueTimeSize);
  m_VideoPlayerSubtitle =
      std::make_unique<CVideoPlayerSubtitle>(&m_overlayContainer, *m_processInfo);
  m_VideoPlayerTeletext = std::make_unique<CDVDTeletextData>(*m_processInfo);
  m_VideoPlayerRadioRDS = std::make_unique<CDVDRadioRDSData>(*m_processInfo);
  m_VideoPlayerAudioID3 = std::make_unique<CVideoPlayerAudioID3>(*m_processInfo);
  m_players_created = true;
}

void CVideoPlayer::DestroyPlayers()
{
  if (!m_players_created)
    return;

  m_VideoPlayerVideo.reset();
  m_VideoPlayerAudio.reset();
  m_VideoPlayerSubtitle.reset();
  m_VideoPlayerTeletext.reset();
  m_VideoPlayerRadioRDS.reset();
  m_VideoPlayerAudioID3.reset();

  m_players_created = false;
}

CVideoPlayer::CVideoPlayer(IPlayerCallback& callback, IPlatformPlayback::Factory factory)
  : IPlayer(callback),
    CThread("VideoPlayer"),
    m_platformFactory(factory),
    m_CurrentAudio(StreamType::AUDIO, VideoPlayer_AUDIO),
    m_CurrentVideo(StreamType::VIDEO, VideoPlayer_VIDEO),
    m_CurrentSubtitle(StreamType::SUBTITLE, VideoPlayer_SUBTITLE),
    m_CurrentTeletext(StreamType::TELETEXT, VideoPlayer_TELETEXT),
    m_CurrentRadioRDS(StreamType::RADIO_RDS, VideoPlayer_RDS),
    m_CurrentAudioID3(StreamType::AUDIO_ID3, VideoPlayer_ID3),
    m_messenger("player"),
    m_outboundEvents(std::make_unique<CJobQueue>(false, 1, CJob::PRIORITY_NORMAL)),
    m_pInputStream(nullptr),
    m_pDemuxer(nullptr),
    m_pSubtitleDemuxer(nullptr),
    m_pCCDemuxer(nullptr),
    m_renderManager(m_clock, this)
{
  m_players_created = false;

  m_dvd.Clear();
  m_State.Clear();

  m_bAbortRequest = false;
  m_offset_pts = 0.0;
  m_playSpeed = DVD_PLAYSPEED_NORMAL;
  m_streamPlayerSpeed = DVD_PLAYSPEED_NORMAL;
  m_caching = CACHESTATE_DONE;
  m_HasVideo = false;
  m_HasAudio = false;

  const int tenthsSeconds = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_QUEUETIMESIZE);

  m_messageQueueTimeSize = static_cast<double>(tenthsSeconds) / 10.0;

  m_SkipCommercials = true;

  m_processInfo.reset(CProcessInfo::CreateInstance());
  // if we have a gui, register the cache
  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());
  m_processInfo->SetSpeed(1.0);
  m_processInfo->SetTempo(1.0);
  m_processInfo->SetFrameAdvance(false);

  CreatePlayers();

  m_error = false;
  m_bCloseRequest = false;
  if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
    system->Register(this);
}

CVideoPlayer::~CVideoPlayer()
{
  if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
    system->Unregister(this);

  CloseFile();
  DestroyPlayers();

  while (m_outboundEvents->IsProcessing())
  {
    m_outboundEvents->WaitForCompletion(10ms);
  }
}

bool CVideoPlayer::OpenFile(const CFileItem& file, const CPlayerOptions &options)
{
  CLog::Log(LOGINFO, "VideoPlayer::OpenFile: {}", CURL::GetRedacted(file.GetPath()));

  if (IsRunning())
  {
    CDVDMsgOpenFile::FileParams params;
    params.m_item = file;
    params.m_options = options;
    m_messenger.Put(std::make_shared<CDVDMsgOpenFile>(params), 1);

    return true;
  }

  m_item = file;
  m_playerOptions = options;

  m_processInfo->SetPlayTimes(0,0,0,0);
  m_bAbortRequest = false;
  m_error = false;
  m_bCloseRequest = false;
  m_renderManager.PreInit();

  Create();
  m_messenger.Init();

  m_callback.OnPlayBackStarted(m_item);

  return true;
}

bool CVideoPlayer::CloseFile(bool reopen)
{
  CLog::Log(LOGINFO, "CVideoPlayer::CloseFile()");

  // set the abort request so that other threads can finish up
  m_bAbortRequest = true;
  m_bCloseRequest = true;
  // OpenStream() bails out on it, StopThread() sets it again
  m_bStop = true;

  // tell demuxer to abort
  if(m_pDemuxer)
    m_pDemuxer->Abort();

  if(m_pSubtitleDemuxer)
    m_pSubtitleDemuxer->Abort();

  if(m_pInputStream)
    m_pInputStream->Abort();

  m_renderManager.UnInit();

  CLog::Log(LOGINFO, "VideoPlayer: waiting for threads to exit");

  // wait for the main thread to finish up
  // since this main thread cleans up all other resources and threads
  // we are done after the StopThread call
  if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
  {
    CSingleExit exitlock(system->GetGfxContext());
    StopThread();
  }
  else
  {
    StopThread();
  }

  m_Edl.Clear();
  CServiceBroker::GetDataCacheCore().Reset();
  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());

  m_HasVideo = false;
  m_HasAudio = false;

  CLog::Log(LOGINFO, "VideoPlayer: finished waiting");
  return true;
}

bool CVideoPlayer::IsPlaying() const
{
  return !m_bStop;
}

void CVideoPlayer::OnStartup()
{
  m_syncStartPtsWait.reset();
  m_CurrentVideo.Clear();
  m_CurrentAudio.Clear();
  m_CurrentSubtitle.Clear();
  m_CurrentTeletext.Clear();
  m_CurrentRadioRDS.Clear();
  m_CurrentAudioID3.Clear();

  UTILS::FONT::ClearTemporaryFonts();
}

bool CVideoPlayer::OpenInputStream()
{
  if (m_pInputStream.use_count() > 1)
    throw std::runtime_error("m_pInputStream reference count is greater than 1");
  m_pInputStream.reset();

  // Flushes keep disc menu overlays, and the closed input stream can no longer remove them
  m_overlayContainer.Clear();

  CLog::Log(LOGINFO, "Creating InputStream");

  m_pInputStream = CDVDFactoryInputStream::CreateInputStream(this, m_item, true);
  if (m_pInputStream == nullptr)
  {
    CLog::Log(LOGERROR, "CVideoPlayer::OpenInputStream - unable to create input stream for [{}]",
              CURL::GetRedacted(m_item.GetPath()));
    return false;
  }

  if (!m_pInputStream->Open())
  {
    CLog::Log(LOGERROR, "CVideoPlayer::OpenInputStream - error opening [{}]",
              CURL::GetRedacted(m_item.GetPath()));
    return false;
  }

  // find any available external subtitles for non dvd files
  if (!m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) &&
      !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
  {
    // find any available external subtitles
    std::vector<std::string> filenames;

    // A library item's source is the file of its tag
    const std::string& source{URIUtils::IsVideoDb(m_item.GetPath()) && m_item.HasVideoInfoTag()
                                  ? m_item.GetVideoInfoTag()->m_strFileNameAndPath
                                  : m_item.GetPath()};

    if (!URIUtils::IsUPnP(source) && !m_item.GetProperty("no-ext-subs-scan").asBoolean(false))
      CUtil::ScanForExternalSubtitles(m_item.GetSubtitleAnchorPath(), filenames,
                                      m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag()
                                                               : nullptr);

    // load any subtitles from file item
    std::string key("subtitle:1");
    for (unsigned s = 1; m_item.HasProperty(key); key = StringUtils::Format("subtitle:{}", ++s))
      filenames.push_back(m_item.GetProperty(key).asString());

    for (unsigned int i=0;i<filenames.size();i++)
    {
      // if vobsub subtitle:
      if (URIUtils::HasExtension(filenames[i], ".idx"))
      {
        std::string strSubFile;
        if (CUtil::FindVobSubPair( filenames, filenames[i], strSubFile))
          AddSubtitleFile(filenames[i], strSubFile);
      }
      else
      {
        if (!CUtil::IsVobSub(filenames, filenames[i] ))
        {
          AddSubtitleFile(filenames[i]);
        }
      }
    } // end loop over all subtitle files
  }

  m_clock.Reset();
  m_dvd.Clear();

  return true;
}

bool CVideoPlayer::OpenDemuxStream()
{
  CloseDemuxer();

  CLog::Log(LOGINFO, "Creating Demuxer");

  int attempts = 10;
  while (!m_bStop && attempts-- > 0)
  {
    m_pDemuxer.reset(CDVDFactoryDemuxer::CreateDemuxer(m_pInputStream));
    if(!m_pDemuxer && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
    {
      continue;
    }
    else if(!m_pDemuxer && m_pInputStream->NextStream() != CDVDInputStream::NEXTSTREAM_NONE)
    {
      CLog::Log(LOGDEBUG, "{} - New stream available from input, retry open", __FUNCTION__);
      continue;
    }
    break;
  }

  if (!m_pDemuxer)
  {
    CLog::Log(LOGERROR, "{} - Error creating demuxer", __FUNCTION__);
    return false;
  }

  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NAV);
  m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
  m_pDemuxer->GetPrograms(m_programs);
  UpdateContent();
  m_demuxerSpeed = DVD_PLAYSPEED_NORMAL;
  m_processInfo->SetStateRealtime(false);

  int64_t len = m_pInputStream->GetLength();
  int64_t tim = m_pDemuxer->GetStreamLength();
  if (len > 0 && tim > 0)
    m_pInputStream->SetReadRate(static_cast<uint32_t>(len * 1000 / tim));

  m_offset_pts = 0;

  SaveInputStreamState();

  return true;
}

void CVideoPlayer::SaveInputStreamState()
{
  if (m_updateStreamDetails)
  {
    CFileItem item;
    UpdateFileItemStreamDetails(item, UpdateStreamDetails::ALWAYS_UPDATE);
    if (item.HasVideoInfoTag())
      m_pInputStream->SaveCurrentState(item.GetVideoInfoTag()->m_streamDetails);
  }
  else
    m_pInputStream->SaveCurrentState({});
}

void CVideoPlayer::CloseDemuxer()
{
  m_pDemuxer.reset();
  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);

  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
}

void CVideoPlayer::UpdateHasVideoAudio()
{
  // a playlist item transition (e.g. music video to audio-only track) reuses this
  // running player instance without a CloseFile(), so a stale true from the previous
  // item must be cleared here if no stream was opened for the current item
  if (m_CurrentVideo.id < 0)
    m_HasVideo = false;
  if (m_CurrentAudio.id < 0)
    m_HasAudio = false;
}

void CVideoPlayer::OpenDefaultStreams(bool reset)
{
  // if input stream dictate, we will open later
  // unless we are loading a bluray playlist directly in which case set now
  const bool noBlurayMenu{m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
                          m_State.menuType == MenuType::NONE};
  if (!noBlurayMenu && (m_dvd.iSelectedAudioStream >= 0 || m_dvd.iSelectedSPUStream >= 0))
    return;

  bool valid;

  // open video stream
  valid   = false;

  PredicateVideoFilter vf(m_processInfo->GetVideoSettings().m_VideoStream);
  for (const auto& stream : m_SelectionStreams.Get(StreamType::VIDEO, vf))
  {
    if (OpenStream(m_CurrentVideo, stream.demuxerId, stream.id, stream.source, reset))
    {
      valid = true;
      break;
    }
  }
  if (!valid)
  {
    CloseStream(m_CurrentVideo, true);
    m_processInfo->ResetVideoCodecInfo();
  }

  // open audio stream
  valid = false;
  if (!m_playerOptions.videoOnly)
  {
    PredicateAudioFilter af(m_processInfo->GetVideoSettings().m_AudioStream, m_playerOptions.preferStereo);
    for (const auto& stream : m_SelectionStreams.Get(StreamType::AUDIO, af))
    {
      if(OpenStream(m_CurrentAudio, stream.demuxerId, stream.id, stream.source, reset))
      {
        valid = true;
        break;
      }
    }
  }

  if(!valid)
  {
    CloseStream(m_CurrentAudio, true);
    m_processInfo->ResetAudioCodecInfo();
  }

  UpdateHasVideoAudio();

  // enable or disable subtitles
  bool visible = m_processInfo->GetVideoSettings().m_SubtitleOn;
  const bool isDefaultVideosettings =
      m_processInfo->GetVideoSettings().m_isDefaultVideoSettings.value_or(true);

  // open subtitle stream
  SelectionStream as = m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream());
  PredicateSubtitlePriority psp(as.language, m_processInfo->GetVideoSettings().m_SubtitleStream);
  valid = false;
  // We need to close CC subtitles to avoid conflicts with external sub stream
  if (m_CurrentSubtitle.source == STREAM_SOURCE_VIDEOMUX)
    CloseStream(m_CurrentSubtitle, false);

  for (const auto& stream : m_SelectionStreams.Get(StreamType::SUBTITLE, psp))
  {
    if (OpenStream(m_CurrentSubtitle, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      // default settings: let the predicates control sub visibility
      // video specific settings: respect the user's choice
      if (isDefaultVideosettings)
      {
        if (!psp.relevant(stream))
          visible = false;

        // Image type subtitles (e.g. VOBSUB) can support "forced" flag on overlays (images)
        // so you need to keep the stream open to parse "forced" flag on each image
        // since we leave the stream open by default, it is necessary to close it
        // if the language does not match the preferences.
        if (!visible && StreamUtils::IsCodecSupportForcedOverlay(stream.codecId) &&
            !stream.language.Matches(as.language))
        {
          valid = false;
        }
      }
      break;
    }
  }

  if (!valid)
  {
    CloseStream(m_CurrentSubtitle, false);
    m_processInfo->ResetSubtitleCodecInfo();
  }

  // only set subtitle visibility if state not stored by dvd navigator, because navigator will restore it (if visible)
  if (!std::dynamic_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream) ||
      m_playerOptions.state.empty())
  {
    // SetEnableStream only if not visible, when visible OpenStream already implied that stream is enabled
    if (valid && !visible)
      SetEnableStream(m_CurrentSubtitle, false);

    SetSubtitleVisibleInternal(visible);
  }

  // open teletext stream
  valid   = false;
  for (const auto& stream : m_SelectionStreams.Get(StreamType::TELETEXT))
  {
    if (OpenStream(m_CurrentTeletext, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      break;
    }
  }
  if(!valid)
    CloseStream(m_CurrentTeletext, false);

  // open RDS stream
  valid   = false;
  for (const auto& stream : m_SelectionStreams.Get(StreamType::RADIO_RDS))
  {
    if (OpenStream(m_CurrentRadioRDS, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      break;
    }
  }
  if(!valid)
    CloseStream(m_CurrentRadioRDS, false);

  // open ID3 stream
  valid = false;
  for (const auto& stream : m_SelectionStreams.Get(StreamType::AUDIO_ID3))
  {
    if (OpenStream(m_CurrentAudioID3, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      break;
    }
  }
  if (!valid)
    CloseStream(m_CurrentAudioID3, false);

  // disable demux streams
  if (NETWORK::IsRemote(m_item) && m_pDemuxer)
  {
    for (auto &stream : m_SelectionStreams.m_Streams)
    {
      if (STREAM_SOURCE_MASK(stream.source) == STREAM_SOURCE_DEMUX)
      {
        if (stream.id != m_CurrentVideo.id && stream.id != m_CurrentAudio.id &&
            stream.id != m_CurrentSubtitle.id && stream.id != m_CurrentTeletext.id &&
            stream.id != m_CurrentRadioRDS.id && stream.id != m_CurrentAudioID3.id)
        {
          m_pDemuxer->EnableStream(stream.demuxerId, stream.id, false);
        }
      }
    }
  }

  if (noBlurayMenu)
    SynchronizeDemuxer();
}

bool CVideoPlayer::ReadPacket(DemuxPacket*& packet, CDemuxStream*& stream)
{

  // check if we should read from subtitle demuxer
  if (m_pSubtitleDemuxer && m_VideoPlayerSubtitle->AcceptsData())
  {
    packet = m_pSubtitleDemuxer->Read();

    if(packet)
    {
      UpdateCorrection(packet, m_offset_pts);
      if(packet->iStreamId < 0)
        return true;

      stream = m_pSubtitleDemuxer->GetStream(packet->demuxerId, packet->iStreamId);
      if (!stream)
      {
        CLog::Log(LOGERROR, "{} - Error demux packet doesn't belong to a valid stream",
                  __FUNCTION__);
        return false;
      }
      if (stream->source == STREAM_SOURCE_NONE)
      {
        m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX_SUB);
        m_SelectionStreams.Update(NULL, m_pSubtitleDemuxer.get());
        UpdateContent();
      }
      return true;
    }
  }

  // read a data frame from stream.
  if (m_pDemuxer)
    packet = m_pDemuxer->Read();

  if (packet)
  {
    // a play item wait ends once the main demuxer reads again
    m_syncWait.reset();

    // stream changed, update and open defaults
    if (packet->iStreamId == DMX_SPECIALID_STREAMCHANGE)
    {
      m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
      m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
      m_pDemuxer->GetPrograms(m_programs);
      UpdateContent();
      OpenDefaultStreams(false);

      // OpenDefaultStreams() returns early while DVD/BD navigation controls stream
      // selection, so reevaluate here as well (we may have switched from/to a radio
      // channel)
      UpdateHasVideoAudio();

      return true;
    }

    UpdateCorrection(packet, m_offset_pts);

    if(packet->iStreamId < 0)
      return true;

    if(m_pDemuxer)
    {
      stream = m_pDemuxer->GetStream(packet->demuxerId, packet->iStreamId);
      if (!stream)
      {
        CLog::Log(LOGERROR, "{} - Error demux packet doesn't belong to a valid stream",
                  __FUNCTION__);
        return false;
      }
      if(stream->source == STREAM_SOURCE_NONE)
      {
        m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
        m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
        UpdateContent();
      }
    }
    return true;
  }
  return false;
}

bool CVideoPlayer::IsValidStream(const CCurrentStream& stream)
{
  if(stream.id<0)
    return true; // we consider non selected as valid

  int source = STREAM_SOURCE_MASK(stream.source);
  if(source == STREAM_SOURCE_TEXT)
    return true;
  if (source == STREAM_SOURCE_DEMUX_SUB)
  {
    CDemuxStream* st = m_pSubtitleDemuxer->GetStream(stream.demuxerId, stream.id);
    if(st == NULL || st->disabled)
      return false;
    if(st->type != stream.type)
      return false;
    return true;
  }
  if (source == STREAM_SOURCE_DEMUX)
  {
    CDemuxStream* st = m_pDemuxer->GetStream(stream.demuxerId, stream.id);
    if(st == NULL || st->disabled)
      return false;
    if(st->type != stream.type)
      return false;

    if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
    {
      if (stream.type == StreamType::AUDIO && st->dvdNavId != m_dvd.iSelectedAudioStream)
        return false;
      if (stream.type == StreamType::SUBTITLE && st->dvdNavId != m_dvd.iSelectedSPUStream)
        return false;
    }

    return true;
  }
  if (source == STREAM_SOURCE_VIDEOMUX)
  {
    CDemuxStream* st = m_pCCDemuxer->GetStream(stream.id);
    if (st == NULL || st->disabled)
      return false;
    if (st->type != stream.type)
      return false;
    return true;
  }

  return false;
}

bool CVideoPlayer::IsBetterStream(const CCurrentStream& current, CDemuxStream* stream)
{
  // Do not reopen non-video streams if we're in video-only mode
  if (m_playerOptions.videoOnly && current.type != StreamType::VIDEO)
    return false;

  if(stream->disabled)
    return false;

  if (m_pInputStream && (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) ||
                         m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY)))
  {
    int source_type;

    source_type = STREAM_SOURCE_MASK(current.source);
    if (source_type != STREAM_SOURCE_DEMUX &&
        source_type != STREAM_SOURCE_NONE)
      return false;

    source_type = STREAM_SOURCE_MASK(stream->source);
    if(source_type != STREAM_SOURCE_DEMUX ||
       stream->type != current.type ||
       stream->uniqueId == current.id)
      return false;

    if (current.type == StreamType::AUDIO && stream->dvdNavId == m_dvd.iSelectedAudioStream)
      return true;
    if (current.type == StreamType::SUBTITLE && stream->dvdNavId == m_dvd.iSelectedSPUStream)
      return true;
    if (current.type == StreamType::VIDEO && current.id < 0)
      return true;
  }
  else
  {
    if(stream->source == current.source &&
       stream->uniqueId == current.id &&
       stream->demuxerId == current.demuxerId)
      return false;

    if(stream->type != current.type)
      return false;

    if (current.type == StreamType::SUBTITLE)
      return false;

    if(current.id < 0)
      return true;
  }
  return false;
}

void CVideoPlayer::CheckBetterStream(CCurrentStream& current, CDemuxStream* stream)
{
  IDVDStreamPlayer* player = GetStreamPlayer(current.player);
  if (!IsValidStream(current) && (player == NULL || player->IsStalled()))
    CloseStream(current, true);

  if (IsBetterStream(current, stream))
    OpenStream(current, stream->demuxerId, stream->uniqueId, stream->source);
}

void CVideoPlayer::Prepare()
{
  // A file opened in place reaches here without OnStartup, so the previous item's selection
  // must be forgotten before its streams open.
  ForgetSubtitleSelection();

  CFFmpegLog::SetLogLevel(1);
  SetPlaySpeed(DVD_PLAYSPEED_NORMAL);
  m_processInfo->SetSpeed(1.0);
  m_processInfo->SetTempo(1.0);
  m_processInfo->SetFrameAdvance(false);
  m_State.Clear();
  m_CurrentVideo.hint.Clear();
  m_CurrentAudio.hint.Clear();
  m_CurrentSubtitle.hint.Clear();
  m_CurrentTeletext.hint.Clear();
  m_CurrentRadioRDS.hint.Clear();
  m_CurrentAudioID3.hint.Clear();
  m_SpeedState.Reset(DVD_NOPTS_VALUE);
  m_offset_pts = 0;
  m_CurrentAudio.lastdts = DVD_NOPTS_VALUE;
  m_CurrentVideo.lastdts = DVD_NOPTS_VALUE;
  m_CurrentAudio.dispTime = 0;
  m_CurrentVideo.dispTime = 0;

  IPlayerCallback *cb = &m_callback;
  CFileItem fileItem = m_item;
  m_outboundEvents->Submit([=]() {
    cb->RequestVideoSettings(fileItem);
  });

  if (auto session = m_platformFactory ? m_platformFactory(m_item) : nullptr)
  {
    // The previous item may have left its decoders and audio sink open for reuse.
    CloseStreamPlayers(false);
    CloseStream(m_CurrentSubtitle, false);
    CloseStream(m_CurrentTeletext, false);
    CloseStream(m_CurrentRadioRDS, false);
    CloseStream(m_CurrentAudioID3, false);
    m_overlayContainer.Clear();
    m_Edl.Clear();
    SetCaching(CACHESTATE_DONE);
    m_processInfo->SetStateStreaming(true);
    m_processInfo->SetStateRealtime(false);
    m_HasAudio = m_HasVideo = true;
    const bool opened = session->Open(m_item, m_playerOptions);
    std::atomic_store(&m_platform, session);
    if (!opened)
    {
      m_error = m_bAbortRequest = true;
      return;
    }
    session->SetVolume(m_platformVolume);
    session->SetMute(m_platformMuted || m_playerOptions.videoOnly);
    session->SetSubTitleDelay(m_processInfo->GetVideoSettings().m_SubtitleDelay);
    if (m_suspendReasons != 0)
      session->SetSpeed(0.0f);
    return;
  }

  // Try to resolve the correct mime type. This can take some time, for example if a requested
  // item is located at a slow/not reachable remote source. So, do mime type detection in vp worker
  // thread, not directly when initializing the player to keep GUI responsible.
  m_item.SetMimeTypeForInternetFile();

  if (!OpenInputStream())
  {
    m_bAbortRequest = true;
    m_error = true;
    return;
  }

  bool discStateRestored = false;
  if (std::shared_ptr<CDVDInputStream::IMenus> ptr =
          std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream))
  {
    CLog::Log(LOGINFO, "VideoPlayer: playing a file with menus");

    if (!m_playerOptions.state.empty() && !(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
                                            m_State.menuType == MenuType::NONE))

    {
      discStateRestored = ptr->SetState(m_playerOptions.state);
    }
    else if (std::shared_ptr<CDVDInputStreamNavigator> nav =
                 std::dynamic_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream))
    {
      nav->EnableSubtitleStream(m_processInfo->GetVideoSettings().m_SubtitleOn);
    }
  }

  if (!OpenDemuxStream())
  {
    m_bAbortRequest = true;
    m_error = true;
    return;
  }

  if (m_processInfo)
    m_processInfo->SetStateStreaming(EvaluateIsStreaming());

  // give players a chance to reconsider now codecs are known
  CreatePlayers();
  m_VideoPlayerAudio->OnPlaybackStart();

  if (!discStateRestored)
    OpenDefaultStreams();

  // Update stack and offsets in fileItem (for Blurays/DVDs)
  m_pInputStream->UpdateStack(fileItem);

  /*
   * Check to see if the demuxer should start at something other than time 0. This will be the case
   * if there was a start time specified as part of the "Start from where last stopped" (aka
   * auto-resume) feature or if there is an EDL cut or commercial break that starts at time 0.
   */
  std::chrono::milliseconds starttime = 0ms;
  if (m_playerOptions.starttime > 0 || m_playerOptions.startpercent > 0)
  {
    if (m_playerOptions.startpercent > 0 && m_pDemuxer)
    {
      std::chrono::milliseconds playerStartTime =
          std::chrono::milliseconds(static_cast<int>((static_cast<double>(
              m_pDemuxer->GetStreamLength() * (m_playerOptions.startpercent / 100.0)))));
      starttime = m_Edl.GetTimeAfterRestoringCuts(playerStartTime);
    }
    else
    {
      starttime =
          m_Edl.GetTimeAfterRestoringCuts(std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::seconds(static_cast<int>(m_playerOptions.starttime))));
    }
    CLog::Log(LOGDEBUG, "{} - Start position set to last stopped position: {}", __FUNCTION__,
              starttime.count());
  }
  else
  {
    const auto hasEdit = m_Edl.InEdit(starttime);
    if (hasEdit)
    {
      const auto& edit = hasEdit.value();
      // save last edit times
      m_Edl.SetLastEditTime(edit->start);
      m_Edl.SetLastEditActionType(edit->action);

      if (edit->action == EDL::Action::CUT)
      {
        starttime = edit->end;
        // The clock can start a little before it, CheckAutoSceneSkip() must not seek to it again
        m_Edl.SetLastEditTime(starttime);
        CLog::Log(LOGDEBUG, "{} - Start position set to end of first cut: {}", __FUNCTION__,
                  starttime.count());

        // If the cut end lands at the start of a commercial break and auto-skip
        // is enabled, advance past it now
        if (m_SkipCommercials)
        {
          const auto commEdit = m_Edl.InEdit(starttime);
          if (commEdit && commEdit.value()->action == EDL::Action::COMM_BREAK)
          {
            CLog::Log(LOGDEBUG,
                      "{} - Start position advanced past commercial break [{} - {}] to: {}",
                      __FUNCTION__, StringUtils::MillisecondsToTimeString(commEdit.value()->start),
                      StringUtils::MillisecondsToTimeString(commEdit.value()->end),
                      commEdit.value()->end.count());
            m_Edl.SetLastEditTime(commEdit.value()->end);
            m_Edl.SetLastEditActionType(EDL::Action::COMM_BREAK);
            starttime = commEdit.value()->end;
          }
        }
      }
      else if (edit->action == EDL::Action::COMM_BREAK)
      {
        if (m_SkipCommercials)
        {
          starttime = edit->end;
          CLog::Log(LOGDEBUG, "{} - Start position set to end of first commercial break: {}",
                    __FUNCTION__, starttime.count());
        }

        CServiceBroker::GetAnnouncementManager()->Announce(
            ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::Commercial{
                StringUtils::SecondsToTimeString(edit->end.count(), TIME_FORMAT_MM_SS)}});
      }
    }
  }

  if (starttime > 0ms)
  {
    double startpts = DVD_NOPTS_VALUE;
    if (m_pDemuxer)
    {
      if (m_pDemuxer->SeekTime(starttime.count(), true, &startpts))
      {
        FlushBuffers(starttime.count() / 1000 * AV_TIME_BASE, true, true,
                     DVD_MSEC_TO_TIME(starttime.count()));
        CLog::Log(LOGDEBUG, "{} - starting demuxer from: {}", __FUNCTION__, starttime.count());
      }
      else
        CLog::Log(LOGDEBUG, "{} - failed to start demuxing from: {}", __FUNCTION__,
                  starttime.count());
    }

    if (m_pSubtitleDemuxer)
    {
      if (m_pSubtitleDemuxer->SeekTime(starttime.count(), true, &startpts))
        CLog::Log(LOGDEBUG, "{} - starting subtitle demuxer from: {}", __FUNCTION__,
                  starttime.count());
      else
        CLog::Log(LOGDEBUG, "{} - failed to start subtitle demuxing from: {}", __FUNCTION__,
                  starttime.count());
    }

    m_clock.Discontinuity(DVD_MSEC_TO_TIME(starttime.count()));
  }

  UpdatePlayState(0);

  SetCaching(CACHESTATE_FLUSH);
}

void CVideoPlayer::ForgetSubtitleSelection()
{
  std::unique_lock lock(m_content.m_section);
  m_content.m_selectedSubtitleIndex = -1;
}

void CVideoPlayer::Process()
{
  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);

  Prepare();

  std::optional<std::chrono::steady_clock::time_point> emptySince;

  while (!m_bAbortRequest)
  {
    // check display lost
    if (IsPresentationSuspended(SuspendReason::DISPLAY_LOST))
    {
      emptySince.reset();
      CThread::Sleep(50ms);
      continue;
    }

    // Does not service messages, like the display-lost guard above. A request from the user ends
    // the hold instead of waiting behind it.
    if (IsPresentationSuspended(SuspendReason::AUDIO_FORMAT_CHANGE))
    {
      if (m_audioFormatHoldRestart.exchange(false))
        m_audioFormatHoldTimer.Set(m_audioFormatHoldTimer.GetInitialTimeoutValue());

      if (!m_bAbortRequest && !m_audioFormatHoldTimer.IsTimePast() && !m_audioChainReady.load() &&
          !HasPendingPlaybackRequest())
      {
        // Published from here: this guard skips the UpdatePlayState below it.
        UpdatePlayState(200);
        CThread::Sleep(50ms);
        continue;
      }
      ReleaseAudioFormatHold();
    }

    // check if in an edit (cut or commercial break) that should be automatically skipped
    if (!Platform())
      CheckAutoSceneSkip();

    // handle messages send to this thread, like seek or demuxer reset requests
    HandleMessages();

    if (m_bAbortRequest)
      break;

    if (auto session = Platform())
    {
      if (!UpdatePlatformState(*session))
        break;
      continue;
    }

    // should we open a new input stream?
    if (!m_pInputStream)
    {
      if (OpenInputStream() == false)
      {
        m_bAbortRequest = true;
        break;
      }
    }

    // should we open a new demuxer?
    if (!m_pDemuxer)
    {
      if (m_pInputStream->NextStream() == CDVDInputStream::NEXTSTREAM_NONE)
        break;

      if (m_pInputStream->IsEOF())
        break;

      if (OpenDemuxStream() == false)
      {
        m_bAbortRequest = true;
        break;
      }

      if (m_processInfo)
        m_processInfo->SetStateStreaming(EvaluateIsStreaming());

      // on channel switch we don't want to close stream players at this
      // time. we'll get the stream change event later
      if (!m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER) ||
          !m_SelectionStreams.m_Streams.empty())
        OpenDefaultStreams();

      UpdatePlayState(0);
    }

    // handle eventual seeks due to playspeed
    HandlePlaySpeed();

    // update player state
    UpdatePlayState(200);

    // make sure we run subtitle process here
    if (m_VideoPlayerSubtitle->HasFileParser())
    {
      m_VideoPlayerSubtitle->Process(m_clock.GetClock() + m_State.time_offset -
                                         m_VideoPlayerVideo->GetSubtitleDelay(),
                                     m_State.time_offset);
    }

    // tell demuxer if we want to fill buffers
    if (m_demuxerSpeed != DVD_PLAYSPEED_PAUSE && m_pDemuxer && m_pInputStream->GetIDemux())
    {
      const bool fillBuffer = m_CurrentAudio.id >= 0 && m_CurrentVideo.id >= 0 &&
                              m_processInfo->GetLevelVQ() < 85 &&
                              m_VideoPlayerAudio->GetLevel() < 85;
      m_pDemuxer->FillBuffer(fillBuffer);
    }

    // If the queues are full, no need to read more, unless the full queue belongs
    // to a stream that replays: its replayed packets are dropped and never reach it
    if ((m_CurrentAudio.id >= 0 && !m_CurrentAudio.replaying &&
         !m_VideoPlayerAudio->AcceptsData()) ||
        (m_CurrentVideo.id >= 0 && !m_CurrentVideo.replaying && !m_VideoPlayerVideo->AcceptsData()))
    {
      if (m_playSpeed == DVD_PLAYSPEED_PAUSE &&
          m_demuxerSpeed != DVD_PLAYSPEED_PAUSE)
      {
        if (m_pDemuxer)
          m_pDemuxer->SetSpeed(DVD_PLAYSPEED_PAUSE);
        m_demuxerSpeed = DVD_PLAYSPEED_PAUSE;
      }
      emptySince.reset();
      CThread::Sleep(10ms);
      continue;
    }

    // adjust demuxer speed; some rtsp servers wants to know for i.e. ff
    // delay pause until queue is full
    if (m_playSpeed != DVD_PLAYSPEED_PAUSE &&
        m_demuxerSpeed != m_playSpeed)
    {
      if (m_pDemuxer)
        m_pDemuxer->SetSpeed(m_playSpeed);
      m_demuxerSpeed = m_playSpeed;
    }

    DemuxPacket* pPacket = NULL;
    CDemuxStream *pStream = NULL;
    const auto readStart = std::chrono::steady_clock::now();
    ReadPacket(pPacket, pStream);
    if (pPacket && !pStream)
    {
      const auto now = std::chrono::steady_clock::now();
      // nothing yet; special packets, dropped input and reads that blocked are progress
      const bool waiting = pPacket->iStreamId == -1 && !pPacket->m_inputDropped &&
                           now - readStart <= EMPTY_PACKET_GRACE;

      /* probably a empty packet, just free it and move on */
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);

      if (!waiting)
      {
        emptySince.reset();
        continue;
      }

      // back off in proportion to how long the demuxer has had nothing
      if (!emptySince)
        emptySince = now;
      else if (now - *emptySince > EMPTY_PACKET_GRACE)
        CThread::Sleep(std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      (now - *emptySince) / EMPTY_PACKET_SLEEP_DIVISOR),
                                  1ms, EMPTY_PACKET_MAX_SLEEP));

      continue;
    }

    emptySince.reset();

    if (!pPacket)
    {
      // when paused, demuxer could be be returning empty
      if (m_playSpeed == DVD_PLAYSPEED_PAUSE)
      {
        CThread::Sleep(10ms);
        continue;
      }

      // check for a still frame state
      if (auto* pStream = m_pInputStream->GetIMenus())
      {
        // stills will be skipped
        if(m_dvd.state == DVDSTATE_STILL)
        {
          if (m_dvd.iDVDStillTime > 0ms)
          {
            const auto now = std::chrono::steady_clock::now();
            const auto duration = now - m_dvd.iDVDStillStartTime;

            if (duration >= m_dvd.iDVDStillTime)
            {
              m_dvd.iDVDStillTime = 0ms;
              m_dvd.iDVDStillStartTime = {};
              m_dvd.state = DVDSTATE_NORMAL;
              pStream->SkipStill();
              continue;
            }
          }
        }
      }

      // closing the old streams drops the queue of a player that is not in sync
      if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
          m_State.menuType == MenuType::NATIVE &&
          ShouldWaitForSync(std::chrono::steady_clock::now()))
      {
        CThread::Sleep(10ms);
        continue;
      }

      // if there is another stream available, reopen demuxer
      CDVDInputStream::ENextStream next = m_pInputStream->NextStream();
      if(next == CDVDInputStream::NEXTSTREAM_OPEN)
      {
        CloseDemuxer();

        SetCaching(CACHESTATE_DONE);
        CLog::Log(LOGINFO, "VideoPlayer: next stream, wait for old streams to be finished");
        // After a jump by the disc program the players were flushed and nothing of the old
        // position is meant to play out. Waiting for their buffers could also wait for drain
        // messages that the queued flush erases.
        CloseStreamPlayers(!m_dvd.seekFlushed);
        m_dvd.seekFlushed = false;

        m_syncStartPtsWait.reset();
        m_CurrentAudio.Clear();
        m_CurrentVideo.Clear();
        m_CurrentSubtitle.Clear();
        continue;
      }

      // input stream asked us to just retry
      if(next == CDVDInputStream::NEXTSTREAM_RETRY)
      {
        CThread::Sleep(100ms);
        continue;
      }

      if (m_CurrentVideo.inited)
      {
        m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::VIDEO_DRAIN));
      }

      m_CurrentAudio.inited = false;
      m_CurrentVideo.inited = false;
      m_CurrentSubtitle.inited = false;
      m_CurrentTeletext.inited = false;
      m_CurrentRadioRDS.inited = false;
      m_CurrentAudioID3.inited = false;

      // if we are caching, start playing it again
      SetCaching(CACHESTATE_DONE);

      // while players are still playing, keep going to allow seekbacks
      if (m_VideoPlayerAudio->HasData() ||
          m_VideoPlayerVideo->HasData())
      {
        CThread::Sleep(100ms);
        continue;
      }

      if (!m_pInputStream->IsEOF())
        CLog::Log(LOGINFO, "{} - eof reading from demuxer", __FUNCTION__);

      break;
    }

    // Drop the packets the demuxer replays after a subtitle stream change
    if (IsReplayedPacket(pStream, pPacket))
    {
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      continue;
    }

    // see if we can find something better to play
    CheckBetterStream(m_CurrentAudio,    pStream);
    CheckBetterStream(m_CurrentVideo,    pStream);
    CheckBetterStream(m_CurrentSubtitle, pStream);
    CheckBetterStream(m_CurrentTeletext, pStream);
    CheckBetterStream(m_CurrentRadioRDS, pStream);
    CheckBetterStream(m_CurrentAudioID3, pStream);

    // demux video stream
    if (m_pCCDemuxer && CheckIsCurrent(m_CurrentVideo, pStream, pPacket))
    {
      if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_SUBTITLES_PARSECAPTIONS))
      {
        bool first = true;
        while (!m_bAbortRequest)
        {
          DemuxPacket *pkt = m_pCCDemuxer->Read(first ? pPacket : NULL);
          if (!pkt)
            break;

          first = false;
          // The number alone misses the 708 stream replacing the 608 one in a single read
          if (!m_SelectionStreams.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX,
                                          m_pCCDemuxer->GetStreams()))
          {
            m_SelectionStreams.Clear(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX);
            m_SelectionStreams.Update(NULL, m_pCCDemuxer.get(), "");
            UpdateContent();
            OpenDefaultStreams(false);
          }
          CDemuxStream *pSubStream = m_pCCDemuxer->GetStream(pkt->iStreamId);
          if (pSubStream && m_CurrentSubtitle.id == pkt->iStreamId && m_CurrentSubtitle.source == STREAM_SOURCE_VIDEOMUX)
            ProcessSubData(pSubStream, pkt);
          else
            CDVDDemuxUtils::FreeDemuxPacket(pkt);
        }
      }
    }

    if (IsInMenuInternal())
    {
      if (auto* menu = m_pInputStream->GetIMenus())
      {
        double correction = menu->GetTimeStampCorrection();
        if (pPacket->dts != DVD_NOPTS_VALUE && pPacket->dts > correction)
          pPacket->dts -= correction;
        if (pPacket->pts != DVD_NOPTS_VALUE && pPacket->pts > correction)
          pPacket->pts -= correction;
      }
      if (m_dvd.syncClock)
      {
        m_clock.Discontinuity(pPacket->dts);
        m_dvd.syncClock = false;
      }
    }

    // process the packet
    ProcessPacket(pStream, pPacket);
  }
}

bool CVideoPlayer::CheckIsCurrent(const CCurrentStream& current,
                                  CDemuxStream* stream,
                                  DemuxPacket* pkg)
{
  if(current.id == pkg->iStreamId &&
     current.demuxerId == stream->demuxerId &&
     current.source == stream->source &&
     current.type == stream->type)
    return true;
  else
    return false;
}

bool CVideoPlayer::IsReplayedPacket(CDemuxStream* stream, DemuxPacket* packet)
{
  for (CCurrentStream* current : {&m_CurrentAudio, &m_CurrentVideo})
  {
    if (!current->replaying || !CheckIsCurrent(*current, stream, packet))
      continue;

    // A packet without timestamps can't be told from a new one, the stream keeps replaying
    const double dts{packet->dts != DVD_NOPTS_VALUE ? packet->dts : packet->pts};
    if (dts == DVD_NOPTS_VALUE)
      return false;

    // current->dts is the last dts the stream got, up to it the packets are replayed and
    // the first one past it ends the replay
    if (current->dts != DVD_NOPTS_VALUE && dts <= current->dts)
      return true;

    current->replaying = false;
    return false;
  }

  return false;
}

void CVideoPlayer::ProcessPacket(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  // process packet if it belongs to selected stream.
  // for dvd's don't allow automatic opening of streams

  if (CheckIsCurrent(m_CurrentAudio, pStream, pPacket))
    ProcessAudioData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentVideo, pStream, pPacket))
    ProcessVideoData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentSubtitle, pStream, pPacket))
    ProcessSubData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentTeletext, pStream, pPacket))
    ProcessTeletextData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentRadioRDS, pStream, pPacket))
    ProcessRadioRDSData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentAudioID3, pStream, pPacket))
    ProcessAudioID3Data(pStream, pPacket);
  else
  {
    CDVDDemuxUtils::FreeDemuxPacket(pPacket); // free it since we won't do anything with it
  }
}

void CVideoPlayer::CheckStreamChanges(CCurrentStream& current, CDemuxStream* stream)
{
  if (current.stream  != (void*)stream
  ||  current.changes != stream->changes)
  {
    /* check so that dmuxer hints or extra data hasn't changed */
    /* if they have, reopen stream */

    if (current.hint != CDVDStreamInfo(*stream, true))
    {
      m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
      m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
      UpdateContent();
      OpenDefaultStreams(false);
    }

    current.stream = (void*)stream;
    current.changes = stream->changes;
  }
}

void CVideoPlayer::ProcessAudioData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentAudio, pStream);

  bool checkcont = CheckContinuity(m_CurrentAudio, pPacket);
  UpdateTimestamps(m_CurrentAudio, pPacket);

  if (checkcont && (m_CurrentAudio.avsync == CCurrentStream::AV_SYNC_CHECK))
    m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_NONE;

  bool drop = false;
  if (CheckPlayerInit(m_CurrentAudio))
    drop = true;

  /*
   * If CheckSceneSkip() returns true then demux point is inside an EDL cut and the packets are dropped.
   */
  if (CheckSceneSkip(m_CurrentAudio))
  {
    drop = true;
  }
  else
  {
    const auto hasEdit = m_Edl.InEdit(GetEdlTime(m_CurrentAudio));
    if (hasEdit && hasEdit.value()->action == EDL::Action::MUTE)
      drop = true;
  }

  m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));

  if (!drop)
    m_CurrentAudio.packets++;
}

void CVideoPlayer::ProcessVideoData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentVideo, pStream);
  bool checkcont = false;

  if( pPacket->iSize != 4) //don't check the EOF_SEQUENCE of stillframes
  {
    checkcont = CheckContinuity(m_CurrentVideo, pPacket);
    UpdateTimestamps(m_CurrentVideo, pPacket);
  }
  if (checkcont && (m_CurrentVideo.avsync == CCurrentStream::AV_SYNC_CHECK))
    m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_NONE;

  bool drop = false;
  if (CheckPlayerInit(m_CurrentVideo))
    drop = true;

  if (CheckSceneSkip(m_CurrentVideo))
    drop = true;

  m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));

  if (!drop)
    m_CurrentVideo.packets++;
}

void CVideoPlayer::ProcessSubData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentSubtitle, pStream);

  UpdateTimestamps(m_CurrentSubtitle, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentSubtitle))
    drop = true;

  if (CheckSceneSkip(m_CurrentSubtitle))
    drop = true;

  m_VideoPlayerSubtitle->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));

  if(m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
    m_VideoPlayerSubtitle->UpdateOverlayInfo(std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream), LIBDVDNAV_BUTTON_NORMAL);
}

void CVideoPlayer::ProcessTeletextData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentTeletext, pStream);

  UpdateTimestamps(m_CurrentTeletext, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentTeletext))
    drop = true;

  if (CheckSceneSkip(m_CurrentTeletext))
    drop = true;

  m_VideoPlayerTeletext->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));
}

void CVideoPlayer::ProcessRadioRDSData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentRadioRDS, pStream);

  UpdateTimestamps(m_CurrentRadioRDS, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentRadioRDS))
    drop = true;

  if (CheckSceneSkip(m_CurrentRadioRDS))
    drop = true;

  m_VideoPlayerRadioRDS->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));
}

void CVideoPlayer::ProcessAudioID3Data(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentAudioID3, pStream);

  UpdateTimestamps(m_CurrentAudioID3, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentAudioID3))
    drop = true;

  if (CheckSceneSkip(m_CurrentAudioID3))
    drop = true;

  m_VideoPlayerAudioID3->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));
}

CacheInfo CVideoPlayer::GetCachingTimes()
{
  CacheInfo info{};

  if (!m_pInputStream || !m_pDemuxer)
    return info;

  XFILE::SCacheStatus status;
  if (!m_pInputStream->GetCacheStatus(&status))
    return info;

  const uint64_t& maxforward = status.maxforward;
  const uint64_t& cached = status.forward;
  const uint32_t& currate = status.currate;
  const uint32_t& maxrate = status.maxrate;
  const uint32_t& lowrate = status.lowrate;

  int64_t length = m_pInputStream->GetLength();
  int64_t remain = length - m_pInputStream->Seek(0, SEEK_CUR);

  if (length <= 0 || remain < 0)
    return info;

  double queueTime = GetQueueTime();
  double play_sbp = DVD_MSEC_TO_TIME(m_pDemuxer->GetStreamLength()) / length;
  double queued = 1000.0 * queueTime / play_sbp;

  info.level = 0.0;
  info.offset = (cached + queued) / length;
  info.time = 0.0;
  info.valid = true;

  if (currate == 0)
    return info;

  // estimated playback time of current cached bytes
  const double cacheTime = (static_cast<double>(cached) / currate) + (queueTime / 1000.0);

  // cache level as current forward bytes / max forward bytes [0.0 - 1.0]
  const double cacheLevel = (maxforward > 0) ? static_cast<double>(cached) / maxforward : 0.0;

  info.time = cacheTime;

  if (lowrate > 0)
  {
    // buffer is full & our read rate is too low
    CLog::Log(LOGDEBUG, "Readrate {} was too low with {} required", lowrate, maxrate);
    info.level = -1.0;
  }
  else
    info.level = cacheLevel;

  return info;
}

bool CVideoPlayer::ShouldDeferSync(bool ready, std::chrono::steady_clock::time_point now)
{
  // EOF can report a NOPTS start while the video worker keeps decoding. Ordinary
  // PLAYER_STARTED messages put the worker in WAITSYNC, where waiting cannot help.
  if (!ready || !m_CurrentVideo.starttimePending || m_CurrentAudio.starttime != DVD_NOPTS_VALUE ||
      m_CurrentVideo.starttime != DVD_NOPTS_VALUE)
  {
    m_syncStartPtsWait.reset();
    return false;
  }

  if (!m_syncStartPtsWait)
    m_syncStartPtsWait = now;
  else if (now - *m_syncStartPtsWait >= 2000ms)
  {
    m_syncStartPtsWait.reset();
    CLog::Log(LOGWARNING,
              "VideoPlayer::Sync - no valid start pts after 2000ms, anchoring clock anyway");
    return false;
  }
  return true;
}

bool CVideoPlayer::ShouldWaitForSync(std::chrono::steady_clock::time_point now)
{
  // a resync that HandlePlaySpeed deferred ends within its own bound
  if (m_syncStartPtsWait)
    return true;

  const auto starting = [](const CCurrentStream& current)
  {
    return current.id >= 0 && current.packets > 0 &&
           current.syncState == IDVDStreamPlayer::SYNC_STARTING;
  };
  const bool busy = (starting(m_CurrentAudio) && m_VideoPlayerAudio->HasData()) ||
                    (starting(m_CurrentVideo) &&
                     (m_VideoPlayerVideo->HasData() || !m_VideoPlayerVideo->IsStalled())) ||
                    m_messenger.GetPacketCount(CDVDMsg::PLAYER_STARTED) > 0;
  if (!busy)
  {
    m_syncWait.reset();
    return false;
  }

  // a player that does not sync within the bound gets the drop at the close
  constexpr auto NAV_SYNC_WAIT_MAX = 2000ms;
  if (!m_syncWait)
    m_syncWait = now;
  return now - *m_syncWait < NAV_SYNC_WAIT_MAX;
}

void CVideoPlayer::HandlePlaySpeed()
{
  const bool isInMenu = IsInMenuInternal();
  const bool tolerateStall =
      isInMenu || (m_CurrentVideo.hint.flags & StreamFlags::FLAG_STILL_IMAGES);

  if (tolerateStall && m_caching != CACHESTATE_DONE)
    SetCaching(CACHESTATE_DONE);

  if (m_caching == CACHESTATE_FULL)
  {
    CacheInfo cache = GetCachingTimes();
    if (cache.valid)
    {
      if (cache.level < 0.0)
      {
        CServiceBroker::GetAnnouncementManager()->Announce(
            ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::SourceSlow{}});
        SetCaching(CACHESTATE_INIT);
      }
      // Note: Previously used cache.level >= 1 would keep video stalled
      // event after cache was full
      // Talk link: https://github.com/xbmc/xbmc/pull/23760
      if (cache.time > m_messageQueueTimeSize)
        SetCaching(CACHESTATE_INIT);
    }
    else
    {
      if ((!m_VideoPlayerAudio->AcceptsData() && m_CurrentAudio.id >= 0) ||
          (!m_VideoPlayerVideo->AcceptsData() && m_CurrentVideo.id >= 0))
        SetCaching(CACHESTATE_INIT);
    }

    // if audio stream stalled, wait until demux queues have filled to 10% before
    // resuming playback. Both audio AND video need to be checked here - checking
    // audio alone means buffering can end while video hasn't recovered at all
    if (m_pInputStream->IsRealtime())
    {
      const bool audioReady = m_CurrentAudio.id < 0 || m_VideoPlayerAudio->GetLevel() > 10;
      const bool videoReady = m_CurrentVideo.id < 0 || m_processInfo->GetLevelVQ() > 10;

      if (audioReady && (videoReady || m_cachingTimer.IsTimePast()))
      {
        if (!videoReady)
        {
          CLog::Log(LOGDEBUG,
                    "Stream stalled, caching timeout reached before video recovered. "
                    "Audio: {} - Video: {}",
                    m_VideoPlayerAudio->GetLevel(), m_processInfo->GetLevelVQ());
        }
        SetCaching(CACHESTATE_INIT);
      }
    }
  }

  if (m_caching == CACHESTATE_INIT)
  {
    // if all enabled streams have been inited we are done
    if ((m_CurrentVideo.id >= 0 || m_CurrentAudio.id >= 0) &&
        (m_CurrentVideo.id < 0 || m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_STARTING) &&
        (m_CurrentAudio.id < 0 || m_CurrentAudio.syncState != IDVDStreamPlayer::SYNC_STARTING))
      SetCaching(CACHESTATE_PLAY);

    // handle exceptions
    if (m_CurrentAudio.id >= 0 && m_CurrentVideo.id >= 0)
    {
      if ((!m_VideoPlayerAudio->AcceptsData() || !m_VideoPlayerVideo->AcceptsData()) &&
          m_cachingTimer.IsTimePast())
      {
        SetCaching(CACHESTATE_DONE);
      }
    }
  }

  if (m_caching == CACHESTATE_PLAY)
  {
    // if all enabled streams have started playing we are done
    if ((m_CurrentVideo.id < 0 || !m_VideoPlayerVideo->IsStalled()) &&
        (m_CurrentAudio.id < 0 || !m_VideoPlayerAudio->IsStalled()))
      SetCaching(CACHESTATE_DONE);
  }

  if (m_caching == CACHESTATE_DONE)
  {
    if (m_playSpeed == DVD_PLAYSPEED_NORMAL && !tolerateStall)
    {
      // take action if audio or video stream is stalled
      if (((m_VideoPlayerAudio->IsStalled() && m_CurrentAudio.inited) ||
           (m_VideoPlayerVideo->IsStalled() && m_CurrentVideo.inited)) &&
          m_syncTimer.IsTimePast())
      {
        if (m_pInputStream->IsRealtime())
        {
          if ((m_CurrentAudio.id >= 0 && m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
               m_VideoPlayerAudio->IsStalled()) ||
              (m_CurrentVideo.id >= 0 && m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
               m_processInfo->GetLevelVQ() == 0))
          {
            CLog::Log(LOGDEBUG, "Stream stalled, start buffering. Audio: {} - Video: {}",
                      m_VideoPlayerAudio->GetLevel(), m_processInfo->GetLevelVQ());

            if (m_VideoPlayerAudio->AcceptsData() && m_VideoPlayerVideo->AcceptsData())
              SetCaching(CACHESTATE_FULL);
            else
              FlushBuffers(DVD_NOPTS_VALUE, false, true);
          }
        }
        else
        {
          // start caching if audio and video have run dry
          if (m_VideoPlayerAudio->GetLevel() <= 50 &&
              m_processInfo->GetLevelVQ() <= 50)
          {
            SetCaching(CACHESTATE_FULL);
          }
          else if (m_CurrentAudio.id >= 0 && m_CurrentAudio.inited &&
                   m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
                   m_VideoPlayerAudio->GetLevel() == 0)
          {
            CLog::Log(LOGDEBUG,"CVideoPlayer::HandlePlaySpeed - audio stream stalled, triggering re-sync");
            FlushBuffers(DVD_NOPTS_VALUE, true, true);
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = (int)GetUpdatedTime();
            mode.backward = false;
            mode.accurate = true;
            mode.sync = true;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
      }
      // care for live streams
      else if (m_pInputStream->IsRealtime())
      {
        // Skip SpeedAdjust for passthrough: the message queue level metric is
        // meaningless because passthrough packets are tiny and drain instantly,
        // so GetLevel() stays near 0. This triggers SetSpeedAdjust(-0.05) immediately
        // and the >10 restore threshold is never reached, causing permanent clock
        // drift at -50ms/s and persistent A/V sync oscillation.
        if (m_CurrentAudio.id >= 0 && !IsPassthrough())
        {
          double adjust = -1.0; // a unique value
          if (m_clock.GetSpeedAdjust() >= 0 && m_VideoPlayerAudio->GetLevel() < 5)
            adjust = -0.05;

          if (m_clock.GetSpeedAdjust() < 0 && m_VideoPlayerAudio->GetLevel() > 10)
            adjust = 0.0;

          if (adjust != -1.0)
          {
            m_clock.SetSpeedAdjust(adjust);
          }
        }
        // An adjustment made while the audio was still decoded would otherwise stand for as
        // long as it is passed through, with nothing left to take it off
        else if (IsPassthrough() && m_clock.GetSpeedAdjust() < 0)
        {
          m_clock.SetSpeedAdjust(0.0);
        }
      }
    }
  }

  // sync streams to clock
  if ((m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC) ||
      (m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC))
  {
    unsigned int threshold = 20;
    if (m_pInputStream->IsRealtime())
      threshold = 40;

    bool video = m_CurrentVideo.id < 0 || (m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC) ||
                 (m_CurrentVideo.packets == 0 && m_CurrentAudio.packets > threshold) ||
                 (!m_VideoPlayerAudio->AcceptsData() && m_processInfo->GetLevelVQ() < 10);
    bool audio = m_CurrentAudio.id < 0 || (m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC) ||
                 (m_CurrentAudio.packets == 0 && m_CurrentVideo.packets > threshold) ||
                 (!m_VideoPlayerVideo->AcceptsData() && m_VideoPlayerAudio->GetLevel() < 10);

    const bool syncAudio = m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC &&
                           (m_CurrentAudio.avsync == CCurrentStream::AV_SYNC_CONT ||
                            m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_INSYNC);
    const bool syncVideo = m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC &&
                           (m_CurrentVideo.avsync == CCurrentStream::AV_SYNC_CONT ||
                            m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC);
    const bool deferNoPts = ShouldDeferSync(video && audio && !syncAudio && !syncVideo,
                                            std::chrono::steady_clock::now());

    if (syncAudio)
    {
      m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_NONE;
      m_VideoPlayerAudio->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, m_clock.GetClock()), 1);
    }
    else if (syncVideo)
    {
      m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_NONE;
      m_CurrentVideo.starttimePending = false;
      m_VideoPlayerVideo->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, m_clock.GetClock()), 1);
    }
    else if (video && audio && !deferNoPts)
    {
      double clock = 0;
      if (m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
        CLog::Log(LOGDEBUG, "VideoPlayer::Sync - Audio - pts: {:f}, cache: {:f}, totalcache: {:f}",
                  m_CurrentAudio.starttime, m_CurrentAudio.cachetime, m_CurrentAudio.cachetotal);
      if (m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
        CLog::Log(LOGDEBUG, "VideoPlayer::Sync - Video - pts: {:f}, cache: {:f}, totalcache: {:f}",
                  m_CurrentVideo.starttime, m_CurrentVideo.cachetime, m_CurrentVideo.cachetotal);

      if (m_CurrentVideo.starttime != DVD_NOPTS_VALUE && m_CurrentVideo.packets > 0 &&
          m_playSpeed == DVD_PLAYSPEED_PAUSE)
      {
        clock = m_CurrentVideo.starttime;
      }
      else if (m_CurrentAudio.starttime != DVD_NOPTS_VALUE && m_CurrentAudio.packets > 0)
      {
        if (m_pInputStream->IsRealtime())
          clock = m_CurrentAudio.starttime - m_CurrentAudio.cachetotal - DVD_MSEC_TO_TIME(400);
        else
          clock = m_CurrentAudio.starttime - m_CurrentAudio.cachetime;

        if (m_CurrentVideo.starttime != DVD_NOPTS_VALUE && (m_CurrentVideo.packets > 0))
        {
          if (m_CurrentVideo.starttime - m_CurrentVideo.cachetotal < clock)
          {
            clock = m_CurrentVideo.starttime - m_CurrentVideo.cachetotal;
          }
          else if (m_CurrentVideo.starttime > m_CurrentAudio.starttime &&
                   !m_pInputStream->IsRealtime())
          {
            const int audioLevel = m_VideoPlayerAudio->GetLevel();
            const double audioTimeMs = m_messageQueueTimeSize * 1000.0 * audioLevel / 100.0;
            const double maxAudioTime = clock + DVD_MSEC_TO_TIME(audioTimeMs);
            if ((m_CurrentVideo.starttime - m_CurrentVideo.cachetotal) > maxAudioTime)
              clock = maxAudioTime;
            else
              clock = m_CurrentVideo.starttime - m_CurrentVideo.cachetotal;
          }
        }
      }
      else if (m_CurrentVideo.starttime != DVD_NOPTS_VALUE && m_CurrentVideo.packets > 0)
      {
        clock = m_CurrentVideo.starttime - m_CurrentVideo.cachetotal;
      }

      m_syncStartPtsWait.reset();
      m_clock.Discontinuity(clock);
      m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_NONE;
      m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_NONE;
      m_CurrentVideo.starttimePending = false;
      m_VideoPlayerAudio->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, clock), 1);
      m_VideoPlayerVideo->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, clock), 1);
      SetCaching(CACHESTATE_DONE);
      UpdatePlayState(0);

      m_syncTimer.Set(3000ms);

      if (!m_State.streamsReady)
      {
        // Activate the fullscreen-video skin now that streams are ready, so
        // video frames will fully paint the swap chain from the first frame
        // the skin is visible.
        if (m_playerOptions.fullscreen)
        {
          CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
        }

        IPlayerCallback *cb = &m_callback;
        CFileItem fileItem = m_item;
        m_outboundEvents->Submit([=]() {
          cb->OnAVStarted(fileItem);
        });
        m_State.streamsReady = true;
      }
    }
    else
    {
      // exceptions for which stream players won't start properly
      // 1. videoplayer has not detected a keyframe within length of demux buffers
      if (m_CurrentAudio.id >= 0 && m_CurrentVideo.id >= 0 &&
          !m_VideoPlayerAudio->AcceptsData() &&
          m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_STARTING &&
          m_VideoPlayerVideo->IsStalled() &&
          m_CurrentVideo.packets > 10)
      {
        m_VideoPlayerAudio->AcceptsData();
        CLog::Log(LOGWARNING, "VideoPlayer::Sync - stream player video does not start, flushing buffers");
        FlushBuffers(DVD_NOPTS_VALUE, true, true);
      }
    }
  }
  else
    m_syncStartPtsWait.reset();

  // handle ff/rw
  if (m_playSpeed != DVD_PLAYSPEED_NORMAL && m_playSpeed != DVD_PLAYSPEED_PAUSE)
  {
    if (isInMenu)
    {
      // this can't be done in menu
      SetPlaySpeed(DVD_PLAYSPEED_NORMAL);

    }
    else
    {
      bool check = true;

      // only check if we have video
      if (m_CurrentVideo.id < 0 || m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_INSYNC)
        check = false;
      // video message queue either initiated or already seen eof
      else if (m_CurrentVideo.inited == false && m_playSpeed >= 0)
        check = false;
      // don't check if time has not advanced since last check
      else if (m_SpeedState.lasttime == GetTime())
        check = false;
      // skip if frame at screen has no valid timestamp
      else if (m_VideoPlayerVideo->GetCurrentPts() == DVD_NOPTS_VALUE)
        check = false;
      // skip if frame on screen has not changed
      else if (m_SpeedState.lastpts == m_VideoPlayerVideo->GetCurrentPts() &&
               (m_SpeedState.lastpts > m_State.dts || m_playSpeed > 0))
        check = false;

      if (check)
      {
        m_SpeedState.lastpts  = m_VideoPlayerVideo->GetCurrentPts();
        m_SpeedState.lasttime = GetTime();

        double error;
        error  = m_clock.GetClock() - m_SpeedState.lastpts;
        error *= m_playSpeed / abs(m_playSpeed);

        // allow a bigger error when going ff, the faster we go
        // the the bigger is the error we allow
        if (m_playSpeed > DVD_PLAYSPEED_NORMAL)
        {
          double errorwin = static_cast<double>(m_playSpeed) / DVD_PLAYSPEED_NORMAL;
          if (errorwin > 8.0)
            errorwin = 8.0;
          error /= errorwin;
        }

        if (error > DVD_MSEC_TO_TIME(1000))
        {
          error  = (m_clock.GetClock() - m_SpeedState.lastseekpts) / 1000;

          // While rewinding, the demuxer resumes from a keyframe before the seek target;
          // seeking again before its read position reaches the clock discards that progress.
          const bool demuxerCatchingUp =
              m_playSpeed < 0 &&
              (m_CurrentVideo.dts == DVD_NOPTS_VALUE || m_CurrentVideo.dts < m_clock.GetClock());

          if (!demuxerCatchingUp &&
              (std::abs(error) > 1000 ||
               (m_VideoPlayerVideo->IsRewindStalled() && std::abs(error) > 100)))
          {
            CLog::Log(LOGDEBUG, "CVideoPlayer::Process - Seeking to catch up, error was: {:f}",
                      error);
            m_SpeedState.lastseekpts = m_clock.GetClock();
            int direction = (m_playSpeed > 0) ? 1 : -1;
            double iTime = (m_clock.GetClock() + m_State.time_offset + 1000000.0 * direction) / 1000;
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = iTime;
            mode.backward = (m_playSpeed < 0);
            mode.accurate = false;
            mode.restore = false;
            mode.trickplay = true;
            mode.sync = false;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
      }
    }
  }

  // reset tempo
  if (!m_State.cantempo)
  {
    float currentTempo = m_processInfo->GetNewTempo();
    if (currentTempo != 1.0f)
    {
      SetTempo(1.0f);
    }
  }
}

bool CVideoPlayer::CheckPlayerInit(CCurrentStream& current)
{
  if (current.inited)
    return false;

  if (current.startpts != DVD_NOPTS_VALUE)
  {
    if(current.dts == DVD_NOPTS_VALUE)
    {
      CLog::Log(LOGDEBUG, "{} - dropping packet type:{} dts:{:f} to get to start point at {:f}",
                __FUNCTION__, current.player, current.dts, current.startpts);
      return true;
    }

    if ((current.startpts - current.dts) > DVD_SEC_TO_TIME(20))
    {
      CLog::Log(LOGDEBUG, "{} - too far to decode before finishing seek", __FUNCTION__);
      if(m_CurrentAudio.startpts != DVD_NOPTS_VALUE)
        m_CurrentAudio.startpts = current.dts;
      if(m_CurrentVideo.startpts != DVD_NOPTS_VALUE)
        m_CurrentVideo.startpts = current.dts;
      if(m_CurrentSubtitle.startpts != DVD_NOPTS_VALUE)
        m_CurrentSubtitle.startpts = current.dts;
      if(m_CurrentTeletext.startpts != DVD_NOPTS_VALUE)
        m_CurrentTeletext.startpts = current.dts;
      if(m_CurrentRadioRDS.startpts != DVD_NOPTS_VALUE)
        m_CurrentRadioRDS.startpts = current.dts;
      if (m_CurrentAudioID3.startpts != DVD_NOPTS_VALUE)
        m_CurrentAudioID3.startpts = current.dts;
    }

    if(current.dts < current.startpts)
    {
      CLog::Log(LOGDEBUG, "{} - dropping packet type:{} dts:{:f} to get to start point at {:f}",
                __FUNCTION__, current.player, current.dts, current.startpts);
      return true;
    }
  }

  if (current.dts != DVD_NOPTS_VALUE)
  {
    current.inited = true;
    current.startpts = current.dts;
  }
  return false;
}

void CVideoPlayer::UpdateCorrection(DemuxPacket* pkt, double correction)
{
  pkt->m_ptsOffsetCorrection = correction;

  if(pkt->dts != DVD_NOPTS_VALUE)
    pkt->dts -= correction;
  if(pkt->pts != DVD_NOPTS_VALUE)
    pkt->pts -= correction;
}

void CVideoPlayer::UpdateTimestamps(CCurrentStream& current, DemuxPacket* pPacket)
{
  double dts = current.dts;
  /* update stored values */
  if(pPacket->dts != DVD_NOPTS_VALUE)
    dts = pPacket->dts;
  else if(pPacket->pts != DVD_NOPTS_VALUE)
    dts = pPacket->pts;

  /* calculate some average duration */
  if(pPacket->duration != DVD_NOPTS_VALUE)
    current.dur = pPacket->duration;
  else if(dts != DVD_NOPTS_VALUE && current.dts != DVD_NOPTS_VALUE)
    current.dur = 0.1 * (current.dur * 9 + (dts - current.dts));

  current.dts = dts;

  current.dispTime = pPacket->dispTime;
}

static void UpdateLimits(double& minimum, double& maximum, double dts)
{
  if(dts == DVD_NOPTS_VALUE)
    return;
  if(minimum == DVD_NOPTS_VALUE || minimum > dts) minimum = dts;
  if(maximum == DVD_NOPTS_VALUE || maximum < dts) maximum = dts;
}

bool CVideoPlayer::CheckContinuity(CCurrentStream& current, DemuxPacket* pPacket)
{
  if (m_playSpeed < DVD_PLAYSPEED_PAUSE)
    return false;

  if( pPacket->dts == DVD_NOPTS_VALUE || current.dts == DVD_NOPTS_VALUE)
    return false;

  double mindts = DVD_NOPTS_VALUE, maxdts = DVD_NOPTS_VALUE;
  UpdateLimits(mindts, maxdts, m_CurrentAudio.dts);
  UpdateLimits(mindts, maxdts, m_CurrentVideo.dts);
  UpdateLimits(mindts, maxdts, m_CurrentAudio.dts_end());
  UpdateLimits(mindts, maxdts, m_CurrentVideo.dts_end());

  /* if we don't have max and min, we can't do anything more */
  if( mindts == DVD_NOPTS_VALUE || maxdts == DVD_NOPTS_VALUE )
    return false;

  double correction = 0.0;
  if( pPacket->dts > maxdts + DVD_MSEC_TO_TIME(1000))
  {
    CLog::Log(LOGDEBUG,
              "CVideoPlayer::CheckContinuity - resync forward :{}, prev:{:f}, curr:{:f}, diff:{:f}",
              current.type, current.dts, pPacket->dts, pPacket->dts - maxdts);
    correction = pPacket->dts - maxdts;
  }

  /* if it's large scale jump, correct for it after having confirmed the jump */
  if (pPacket->dts + DVD_MSEC_TO_TIME(1000) < current.dts_end())
  {
    CLog::Log(
        LOGDEBUG,
        "CVideoPlayer::CheckContinuity - resync backward :{}, prev:{:f}, curr:{:f}, diff:{:f}",
        current.type, current.dts, pPacket->dts, pPacket->dts - current.dts);
    correction = pPacket->dts - current.dts_end();
  }
  else if(pPacket->dts < current.dts)
  {
    CLog::Log(LOGDEBUG,
              "CVideoPlayer::CheckContinuity - wrapback :{}, prev:{:f}, curr:{:f}, diff:{:f}",
              current.type, current.dts, pPacket->dts, pPacket->dts - current.dts);
  }

  double lastdts = pPacket->dts;
  if(correction != 0.0)
  {
    // we want the dts values of two streams to close, or for one to be invalid (e.g. from a missing audio stream)
    double this_dts = pPacket->dts;
    double that_dts =
        current.type == StreamType::AUDIO ? m_CurrentVideo.lastdts : m_CurrentAudio.lastdts;

    if (m_CurrentAudio.id == -1 || m_CurrentVideo.id == -1 ||
       current.lastdts == DVD_NOPTS_VALUE ||
       fabs(this_dts - that_dts) < DVD_MSEC_TO_TIME(1000))
    {
      m_offset_pts += correction;
      UpdateCorrection(pPacket, correction);
      lastdts = pPacket->dts;
      CLog::Log(LOGDEBUG, "CVideoPlayer::CheckContinuity - update correction: {:f}", correction);
      if (current.avsync == CCurrentStream::AV_SYNC_CHECK)
        current.avsync = CCurrentStream::AV_SYNC_CONT;
    }
    else
    {
      // not sure yet - flags the packets as unknown until we get confirmation on another audio/video packet
      pPacket->dts = DVD_NOPTS_VALUE;
      pPacket->pts = DVD_NOPTS_VALUE;
    }
  }
  else
  {
    if (current.avsync == CCurrentStream::AV_SYNC_CHECK)
      current.avsync = CCurrentStream::AV_SYNC_CONT;
  }
  current.lastdts = lastdts;
  return true;
}

std::chrono::milliseconds CVideoPlayer::GetEdlTime(const CCurrentStream& current) const
{
  // Input streams that own their timeline (bluray://, dvd://) hand the demuxer a raw stream
  // whose timestamps restart from zero whenever the demuxer is reopened - for instance after
  // an EDL skip that crosses a clip boundary. CheckContinuity() absorbs that jump into
  // m_offset_pts to keep the player clock monotonic, which leaves (dts + m_offset_pts) back
  // near zero rather than at the real position. Such streams stamp packets with the
  // input stream's own display time, so prefer that as the EDL reference.
  if (current.dispTime > 0)
    return std::chrono::milliseconds(current.dispTime);

  return std::chrono::milliseconds(DVD_TIME_TO_MSEC(current.dts + m_offset_pts));
}

std::chrono::milliseconds CVideoPlayer::GetSourceStreamLength() const
{
  // Sources played through an input stream that provides its own timings (eg. bluray:// and
  // dvd://) present the demuxer with a raw stream carrying no container duration, so
  // GetStreamLength() reports 0. Fall back to the input stream, which knows the real length.
  if (m_pDemuxer)
  {
    if (const auto length{std::chrono::milliseconds(m_pDemuxer->GetStreamLength())}; length > 0ms)
      return length;
  }

  if (m_pInputStream)
  {
    CDVDInputStream::ITimes* pTimes = m_pInputStream->GetITimes();
    CDVDInputStream::IDisplayTime* pDisplayTime = m_pInputStream->GetIDisplayTime();
    if (CDVDInputStream::ITimes::Times times; pTimes && pTimes->GetTimes(times))
      return std::chrono::milliseconds(DVD_TIME_TO_MSEC(times.ptsEnd - times.ptsStart));
    if (pDisplayTime && pDisplayTime->GetTotalTime() > 0)
      return std::chrono::milliseconds(pDisplayTime->GetTotalTime());
  }

  return 0ms;
}

bool CVideoPlayer::CheckSceneSkip(const CCurrentStream& current)
{
  if (!m_Edl.HasEdits())
    return false;

  if(current.dts == DVD_NOPTS_VALUE)
    return false;

  if(current.inited == false)
    return false;

  const auto hasEdit = m_Edl.InEdit(GetEdlTime(current));
  return hasEdit && hasEdit.value()->action == EDL::Action::CUT;
}

bool CVideoPlayer::IsNearStreamEnd(std::chrono::milliseconds time) const
{
  // Cut/skip time arithmetic can produce a result fractionally past the true stream end due to
  // millisecond rounding, which would cause the demuxer to stall rather than ending cleanly.
  const auto streamLength{GetSourceStreamLength()};
  return streamLength > 0ms && time + 50ms >= streamLength;
}

void CVideoPlayer::QueueAutoSceneSkip(std::chrono::milliseconds seekTime)
{
  if (IsNearStreamEnd(seekTime))
  {
    CLog::Log(LOGDEBUG, "{} - Resolved EDL skip target [{}] is at/near EOF [{}]. Ending playback.",
              __FUNCTION__, StringUtils::MillisecondsToTimeString(seekTime),
              StringUtils::MillisecondsToTimeString(GetSourceStreamLength()));

    SetCaching(CACHESTATE_DONE);

    // Abort the processing loop immediately, but keep the playback result as "ended".
    // The caller sets LastEditTime and suppresses any re-trigger (the player is terminating)
    m_bCloseRequest = false;
    m_error = false;
    m_bAbortRequest = true;

    // No point queueing the seek - the loop is terminating, and seeking to the stream end
    // only costs a demuxer seek and a buffer flush before it does.
    return;
  }

  CDVDMsgPlayerSeek::CMode mode;
  mode.time = seekTime.count();
  mode.backward = true;
  mode.accurate = true;
  mode.restore = false;
  mode.trickplay = false;
  mode.sync = true;
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
}

void CVideoPlayer::MarkCommBreakSkipped(const EDL::Edit& edit, std::chrono::milliseconds seekTime)
{
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::PlayerEvent{
      ANNOUNCEMENT::EVENT::PLAYER::Commercial{StringUtils::SecondsToTimeString(
          std::chrono::duration_cast<std::chrono::seconds>(edit.end - edit.start).count(),
          TIME_FORMAT_MM_SS)}});

  // use resolved seek target, not edit.start, to also suppress
  // adjacent commercial breaks encountered while seeking
  m_Edl.SetLastEditTime(seekTime);
  m_Edl.SetLastEditActionType(EDL::Action::COMM_BREAK);
}

void CVideoPlayer::CheckAutoSceneSkip()
{
  if (!m_Edl.HasEdits())
    return;

  // Check that there is an audio and video stream.
  if((m_CurrentAudio.id < 0 || m_CurrentAudio.syncState != IDVDStreamPlayer::SYNC_INSYNC) ||
     (m_CurrentVideo.id < 0 || m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_INSYNC))
    return;

  // If there is a startpts defined for either the audio or video stream then VideoPlayer is still
  // still decoding frames to get to the previously requested seek point.
  if (m_CurrentAudio.inited == false ||
      m_CurrentVideo.inited == false)
    return;

  // m_State is refreshed only every 200 ms, so up to that much of a break would be shown before
  // skipping it. Advance its time by what the clock moved since, unless a seek lies in between.
  // The time without the cuts can't be used for that, as it stands still inside a cut.
  std::chrono::milliseconds correctClock{llrint(m_State.timeInFile)};
  const double elapsed{GetCaughtUpClock() - m_stateClock};
  if (elapsed > 0 && elapsed < DVD_MSEC_TO_TIME(1000))
    correctClock += std::chrono::milliseconds{llrint(DVD_TIME_TO_MSEC(elapsed))};

  auto hasEdit = m_Edl.InEdit(correctClock);

  // The renderer shows pictures ahead of the clock by its display latency, and the picture on
  // screen when a skip starts stays there until the seek is done. Skip a commercial break that
  // early, plus a margin for the time the skip takes to reach the renderer.
  if (!hasEdit && m_playSpeed == DVD_PLAYSPEED_NORMAL && m_SkipCommercials)
  {
    constexpr std::chrono::milliseconds SKIP_MARGIN{100};
    const std::chrono::milliseconds lead{
        std::max(0ll, llrint(DVD_TIME_TO_MSEC(m_renderManager.GetDisplayLatency()))) +
        SKIP_MARGIN.count()};
    auto ahead = m_Edl.InEdit(correctClock + lead);
    if (ahead && ahead.value()->action == EDL::Action::COMM_BREAK)
    {
      if (m_Edl.GetLastEditTime() != m_Edl.GetNextPlayableTime(ahead.value()->end))
        CLog::Log(LOGDEBUG, "{} - Commercial break [{}] is less than {} ms ahead of the clock.",
                  __FUNCTION__, StringUtils::MillisecondsToTimeString(ahead.value()->start),
                  lead.count());
      hasEdit = std::move(ahead);
    }
  }

  if (!hasEdit)
  {
    // @note: Users are allowed to jump back into EDL commercial breaks
    // do not reset the last edit time if the last surpassed edit is a commercial break
    if (m_Edl.GetLastEditActionType() != EDL::Action::COMM_BREAK)
    {
      m_Edl.ResetLastEditTime();
    }
    return;
  }

  const auto& edit = hasEdit.value();
  if (edit->action == EDL::Action::CUT)
  {
    if (m_playSpeed > 0 || (m_playSpeed < 0 && edit->end - edit->start > 1s))
    {
      // Seeking either goes to the start or the end of the cut depending on the play direction.
      std::chrono::milliseconds seek = m_playSpeed >= 0 ? m_Edl.GetNextPlayableTime(edit->end)
                                                        : m_Edl.GetPrevPlayableTime(edit->start);

      // If the resolved seek target lands at the start of a commercial break and
      // auto-skip is enabled, absorb it into this seek so no frames are rendered
      // before the second CheckAutoSceneSkip cycle would otherwise fire.
      // The COMM_BREAK edit is preserved so the user can still seek back into it.
      const std::chrono::milliseconds cutEndSeek{seek};
      std::optional<EDL::Edit> absorbedCommBreak;
      if (m_playSpeed >= 0 && m_SkipCommercials)
      {
        const auto commEdit = m_Edl.InEdit(seek);
        if (commEdit && commEdit.value()->action == EDL::Action::COMM_BREAK)
        {
          absorbedCommBreak = *commEdit.value();
          seek = m_Edl.GetNextPlayableTime(commEdit.value()->end);
        }
      }

      // Act - and log - only once per resolved target. This is re-entered on every pass for as
      // long as the clock is still inside the cut, which it can be after the seek too: it can
      // start a little before the end of the cut.
      if (m_Edl.GetLastEditTime() != seek)
      {
        // Report correctClock, not GetTime(): the edit boundaries are in raw source time, whereas
        // GetTime() has already had the preceding cuts removed and so would not line up with them.
        CLog::Log(LOGDEBUG, "{} - Clock in EDL cut [{} - {}]: {}. Automatically skipping over.",
                  __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->start),
                  StringUtils::MillisecondsToTimeString(edit->end),
                  StringUtils::MillisecondsToTimeString(correctClock));

        if (absorbedCommBreak)
        {
          CLog::Log(LOGDEBUG,
                    "{} - CUT seek target [{}] lands in commercial break [{} - {}]; "
                    "advancing past it in single seek.",
                    __FUNCTION__, StringUtils::MillisecondsToTimeString(cutEndSeek),
                    StringUtils::MillisecondsToTimeString(absorbedCommBreak->start),
                    StringUtils::MillisecondsToTimeString(absorbedCommBreak->end));
        }

        if (m_playSpeed >= 0 && seek != edit->end)
        {
          CLog::Log(LOGDEBUG, "{} - Resolved cut end [{}] to next playable point [{}].",
                    __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->end),
                    StringUtils::MillisecondsToTimeString(seek));
        }
        else if (m_playSpeed < 0 && seek != edit->start)
        {
          CLog::Log(LOGDEBUG, "{} - Resolved cut start [{}] to prev playable point [{}].",
                    __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->start),
                    StringUtils::MillisecondsToTimeString(seek));
        }

        QueueAutoSceneSkip(seek);
        m_Edl.SetLastEditTime(seek);
        m_Edl.SetLastEditActionType(edit->action);
      }
    }
  }
  else if (edit->action == EDL::Action::COMM_BREAK)
  {
    // marker for commbreak may be inaccurate. allow user to skip into break from the back
    const std::chrono::milliseconds seek = m_Edl.GetNextPlayableTime(edit->end);

    // Compare against correctClock: edit->end is in raw source time, whereas GetTime() has already
    // had the preceding cuts removed and would make this test progressively too permissive as
    // total cut time grows.
    if (m_playSpeed >= 0 && m_Edl.GetLastEditTime() != seek && correctClock < edit->end - 1s)
    {
      MarkCommBreakSkipped(*edit, seek);

      if (m_SkipCommercials)
      {
        // Report correctClock, not GetTime() - see the equivalent note in the CUT branch above.
        CLog::Log(LOGDEBUG,
                  "{} - Clock in commercial break [{} - {}]: {}. Automatically skipping to next "
                  "playable point [{}].",
                  __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->start),
                  StringUtils::MillisecondsToTimeString(edit->end),
                  StringUtils::MillisecondsToTimeString(correctClock),
                  StringUtils::MillisecondsToTimeString(seek));

        QueueAutoSceneSkip(seek);
      }
    }
  }
}

void CVideoPlayer::SynchronizeDemuxer()
{
  if(IsCurrentThread())
    return;
  if(!m_messenger.IsInited())
    return;

  auto message = std::make_shared<CDVDMsgGeneralSynchronize>(500ms, SYNCSOURCE_PLAYER);
  m_messenger.Put(message);
  message->Wait(m_bStop, 0);
}

IDVDStreamPlayer* CVideoPlayer::GetStreamPlayer(unsigned int target)
{
  if(target == VideoPlayer_AUDIO)
    return m_VideoPlayerAudio.get();
  if(target == VideoPlayer_VIDEO)
    return m_VideoPlayerVideo.get();
  if(target == VideoPlayer_SUBTITLE)
    return m_VideoPlayerSubtitle.get();
  if(target == VideoPlayer_TELETEXT)
    return m_VideoPlayerTeletext.get();
  if(target == VideoPlayer_RDS)
    return m_VideoPlayerRadioRDS.get();
  if (target == VideoPlayer_ID3)
    return m_VideoPlayerAudioID3.get();
  return NULL;
}

void CVideoPlayer::SendPlayerMessage(std::shared_ptr<CDVDMsg> pMsg, unsigned int target)
{
  IDVDStreamPlayer* player = GetStreamPlayer(target);
  if(player)
    player->SendMessage(std::move(pMsg), 0);
}

bool CVideoPlayer::UpdateClosingItem(CFileItem& item, bool& closed)
{
  if (auto session = Platform())
  {
    const auto state = session->GetState();
    std::unique_lock lock(m_StateSection);
    m_State.time = state.positionMs;
    m_State.timeMax = state.durationMs;
    return m_State.streamsReady;
  }

  const bool openedOnPlaylist{IsBlurayPlaylist(item.GetDynPath())};
  UpdateFileItemStreamDetails(item, UpdateStreamDetails::UPDATE_IF_FLAGGED);

  // For blurays/DVDs played through the menu, the last stream may not be the main title
  // In which case get the main title stream details
  // If we determine it was stopped in a menu then closed should be false (and the OnPlaybackEnded routines triggered)
  //  and m_State can be set to show we are finished (so a bookmark isn't created) by setting time to timeMax
  // If we decide nothing was played then the state is cleared
  // For other input streams no action is taken (as NONE is returned by the default virtual function)
  constexpr double STREAM_FINISHED{std::numeric_limits<double>::max()};
  switch (m_pInputStream->UpdateItemFromSavedStates(item, m_State.time, closed))
  {
    using enum CDVDInputStream::UpdateState;
    case FINISHED:
      m_State.timeMax = m_State.time = STREAM_FINISHED;
      break;
    case NOT_PLAYED:
      m_State.Clear();
      // A playlist opened on its own is what played, however short, and a DVD's settings are always
      // its own file's. What a Blu-ray menu would play isn't known.
      return openedOnPlaylist || m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD);
    case NONE:
      break;
  }
  return true;
}

void CVideoPlayer::ClosePlatform()
{
  if (!m_platformFactory)
    return;
  if (auto session = std::atomic_exchange(&m_platform, std::shared_ptr<IPlatformPlayback>{}))
  {
    session->Close();
    m_HasAudio = m_HasVideo = false;
    m_processInfo->SetVideoRender(false);
    m_processInfo->SetStateSeeking(false);
  }
}

bool CVideoPlayer::UpdatePlatformState(IPlatformPlayback& session)
{
  const auto state = session.GetState();
  using enum IPlatformPlayback::Status;
  if (state.status == FAILED || state.status == ENDED)
  {
    m_error = state.status == FAILED;
    return false;
  }

  bool started{false};
  {
    std::unique_lock lock(m_StateSection);
    m_State.canpause = true;
    m_State.canseek = state.status == READY && state.durationMs > 0;
    m_State.timeInFile = m_State.time = state.positionMs;
    m_State.timeMax = state.durationMs;
    started = state.status == READY && !m_State.streamsReady;
    if (started)
      m_State.streamsReady = true;
  }
  m_processInfo->SetPlayTimes(0, state.positionMs, 0, state.durationMs);
  if (started)
  {
    m_processInfo->SetVideoRender(true);
    if (m_playerOptions.fullscreen)
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
    m_outboundEvents->Submit([cb = &m_callback, item = m_item]() { cb->OnAVStarted(item); });
  }
  return true;
}

void CVideoPlayer::HandlePlatformMessage(IPlatformPlayback& session,
                                         const std::shared_ptr<CDVDMsg>& msg)
{
  switch (msg->GetMessageType())
  {
    case CDVDMsg::PLAYER_SETSPEED:
      m_playSpeed = std::static_pointer_cast<CDVDMsgPlayerSetSpeed>(msg)->GetSpeed();
      if (m_suspendReasons == 0)
        session.SetSpeed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL);
      m_processInfo->SetSpeed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL);
      break;
    case CDVDMsg::PLAYER_SEEK:
    {
      const auto seek = std::static_pointer_cast<CDVDMsgPlayerSeek>(msg);
      const auto state = session.GetState();
      const int64_t target = llrint(seek->GetTime()) + (seek->GetRelative() ? state.positionMs : 0);
      if (state.durationMs > 0)
        session.SeekTime(std::clamp<int64_t>(target, 0, state.durationMs));
      m_processInfo->SetStateSeeking(false);
      break;
    }
    case CDVDMsg::PLAYER_SET_AUDIOSTREAM:
      session.SetAudioStream(
          std::static_pointer_cast<CDVDMsgPlayerSetAudioStream>(msg)->GetStreamId());
      break;
    case CDVDMsg::PLAYER_SET_SUBTITLESTREAM:
      session.SetSubtitle(
          std::static_pointer_cast<CDVDMsgPlayerSetSubtitleStream>(msg)->GetStreamId());
      break;
    case CDVDMsg::PLAYER_SET_SUBTITLESTREAM_VISIBLE:
      session.SetSubtitleVisible(std::static_pointer_cast<CDVDMsgBool>(msg)->m_value);
      break;
    case CDVDMsg::SUBTITLE_ADDFILE:
      session.AddSubtitle(std::static_pointer_cast<CDVDMsgType<std::string>>(msg)->m_value);
      break;
    default:
      break;
  }
}

void CVideoPlayer::SetMute(bool muted)
{
  m_platformMuted = muted;
  if (auto session = Platform())
    session->SetMute(muted || m_playerOptions.videoOnly);
}

void CVideoPlayer::SetVolume(float volume)
{
  m_platformVolume = volume;
  if (auto session = Platform())
    session->SetVolume(volume);
}

void CVideoPlayer::OnExit()
{
  CLog::Log(LOGINFO, "CVideoPlayer::OnExit()");

  // The loop can exit on abort without reaching the release in it.
  ReleaseAudioFormatHold();

  // set event to inform openfile something went wrong in case openfile is still waiting for this event
  SetCaching(CACHESTATE_DONE);

  // close each stream
  if (!m_bAbortRequest)
    CLog::Log(LOGINFO, "VideoPlayer: eof, waiting for queues to empty");

  CFileItem fileItem(m_item);
  const bool played{UpdateClosingItem(fileItem, m_bCloseRequest)};
  ClosePlatform();

  CloseStreamPlayers(!m_bAbortRequest);
  CloseStream(m_CurrentTeletext,!m_bAbortRequest);
  CloseStream(m_CurrentRadioRDS, !m_bAbortRequest);
  CloseStream(m_CurrentAudioID3, !m_bAbortRequest);
  // the generalization principle was abused for subtitle player. actually it is not a stream player like
  // video and audio. subtitle player does not run on its own thread, hence waitForBuffers makes
  // no sense here. waitForBuffers is abused to clear subtitle overlays (false clears them)
  // subtitles are added from video player. after video player has finished, overlays have to be cleared.
  CloseStream(m_CurrentSubtitle, false);
  m_overlayContainer.Clear();

  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);

  IPlayerCallback *cb = &m_callback;
  if (played)
  {
    CVideoSettings vs = m_processInfo->GetVideoSettings();
    m_outboundEvents->Submit([=]() { cb->StoreVideoSettings(fileItem, vs); });
  }

  CBookmark bookmark;
  bookmark.totalTimeInSeconds = 0;
  bookmark.timeInSeconds = 0;
  if (m_State.startTime == 0)
  {
    bookmark.totalTimeInSeconds = m_State.timeMax / 1000;
    bookmark.timeInSeconds = m_State.time / 1000;
  }
  bookmark.player = m_name;
  bookmark.playerState = GetPlayerState();
  m_outboundEvents->Submit([=]() {
    cb->OnPlayerCloseFile(fileItem, bookmark);
  });

  // destroy objects
  m_renderManager.Flush(false, false);
  m_pDemuxer.reset();
  m_pSubtitleDemuxer.reset();
  m_subtitleDemuxerMap.clear();
  m_pCCDemuxer.reset();
  if (m_pInputStream.use_count() > 1)
    throw std::runtime_error("m_pInputStream reference count is greater than 1");
  m_pInputStream.reset();

  // clean up all selection streams
  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NONE);

  m_messenger.End();

  CFFmpegLog::ClearLogLevel();
  m_bStop = true;

  bool error = m_error;
  bool close = m_bCloseRequest;
  m_outboundEvents->Submit([=]() {
    if (close)
      cb->OnPlayBackStopped();
    else if (error)
      cb->OnPlayBackError();
    else
      cb->OnPlayBackEnded();
  });
}

void CVideoPlayer::HandleMessages()
{
  std::shared_ptr<CDVDMsg> pMsg = nullptr;

  // The native pipeline supplies no packets to block on. Wake for commands
  // immediately, otherwise sample the session clock and terminal state.
  auto timeout = Platform() ? 50ms : 0ms;
  while (m_messenger.Get(pMsg, timeout) == MSGQ_OK)
  {
    timeout = 0ms;
    if (pMsg->IsType(CDVDMsg::PLAYER_OPENFILE) &&
        m_messenger.GetPacketCount(CDVDMsg::PLAYER_OPENFILE) == 0)
    {
      CDVDMsgOpenFile& msg(*std::static_pointer_cast<CDVDMsgOpenFile>(pMsg));

      IPlayerCallback *cb = &m_callback;
      CFileItem fileItem(m_item);
      bool played{true};
      // Leaving a playlist here isn't its end, eg. a seek into another part of a disc stack, so it
      // is saved as opened and not judged stopped or finished
      if (IsBlurayPlaylist(fileItem.GetDynPath()))
        UpdateFileItemStreamDetails(fileItem, UpdateStreamDetails::UPDATE_IF_FLAGGED);
      else
      {
        bool closed{true};
        played = UpdateClosingItem(fileItem, closed);
      }
      if (played)
      {
        CVideoSettings vs = m_processInfo->GetVideoSettings();
        m_outboundEvents->Submit([=]() { cb->StoreVideoSettings(fileItem, vs); });
      }

      CBookmark bookmark;
      bookmark.totalTimeInSeconds = 0;
      bookmark.timeInSeconds = 0;
      if (m_State.startTime == 0)
      {
        bookmark.totalTimeInSeconds = m_State.timeMax / 1000;
        bookmark.timeInSeconds = m_State.time / 1000;
      }
      bookmark.player = m_name;
      bookmark.playerState = GetPlayerState();
      m_outboundEvents->Submit([=]() {
        cb->OnPlayerCloseFile(fileItem, bookmark);
      });

      m_item = msg.GetItem();
      m_playerOptions = msg.GetOptions();

      m_processInfo->SetPlayTimes(0,0,0,0);

      m_outboundEvents->Submit([cb, item = m_item]() { cb->OnPlayBackStarted(item); });

      if (Platform())
        ClosePlatform();
      else
        FlushBuffers(DVD_NOPTS_VALUE, true, true);
      m_renderManager.Flush(false, false);
      m_pDemuxer.reset();
      m_pSubtitleDemuxer.reset();
      m_subtitleDemuxerMap.clear();
      m_pCCDemuxer.reset();
      if (m_pInputStream.use_count() > 1)
        throw std::runtime_error("m_pInputStream reference count is greater than 1");
      m_pInputStream.reset();

      m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NONE);

      Prepare();
    }
    else if (auto session = Platform(); session && !pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE) &&
                                        !pMsg->IsType(CDVDMsg::PLAYER_AVCHANGE))
    {
      HandlePlatformMessage(*session, pMsg);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SEEK) &&
        m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK) == 0 &&
        m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER) == 0)
    {
      CDVDMsgPlayerSeek& msg(*std::static_pointer_cast<CDVDMsgPlayerSeek>(pMsg));

      if (!m_State.canseek)
      {
        m_processInfo->SetStateSeeking(false);
        continue;
      }

      // skip seeks if player has not finished the last seek
      if (m_CurrentVideo.id >= 0 &&
          m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_INSYNC)
      {
        double now = m_clock.GetAbsoluteClock();
        if (m_playSpeed == DVD_PLAYSPEED_NORMAL &&
            (now - m_State.lastSeek)/1000 < 2000 &&
            !msg.GetAccurate())
        {
          m_processInfo->SetStateSeeking(false);
          continue;
        }
      }

      if (!msg.GetTrickPlay())
      {
        m_processInfo->SeekFinished(0);
        SetCaching(CACHESTATE_FLUSH);
      }

      double start = DVD_NOPTS_VALUE;

      double time = msg.GetTime();
      if (msg.GetRelative())
        time = (m_clock.GetClock() + m_State.time_offset) / 1000l + time;

      time = msg.GetRestore()
                 ? m_Edl.GetTimeAfterRestoringCuts(std::chrono::milliseconds(std::lround(time)))
                       .count()
                 : time;

      bool accurate = msg.GetAccurate();
      bool backward = msg.GetBackward();

      // Skip a commercial break now, CheckAutoSceneSkip() would show a picture of it first.
      if (m_SkipCommercials && m_playSpeed >= 0 && !msg.GetTrickPlay())
      {
        const std::chrono::milliseconds target(std::lround(time));
        const auto commEdit = m_Edl.InEdit(target);
        if (commEdit && commEdit.value()->action == EDL::Action::COMM_BREAK &&
            target < commEdit.value()->end - 1s)
        {
          const auto& edit = commEdit.value();
          const std::chrono::milliseconds seek = m_Edl.GetNextPlayableTime(edit->end);

          // Leave a break at the end of the stream to CheckAutoSceneSkip(), which ends playback.
          if (m_Edl.GetLastEditTime() != seek && !IsNearStreamEnd(seek))
          {
            CLog::Log(LOGDEBUG,
                      "{} - Seek target {} is in commercial break [{} - {}]. Seeking to next "
                      "playable point [{}] instead.",
                      __FUNCTION__, StringUtils::MillisecondsToTimeString(target),
                      StringUtils::MillisecondsToTimeString(edit->start),
                      StringUtils::MillisecondsToTimeString(edit->end),
                      StringUtils::MillisecondsToTimeString(seek));

            MarkCommBreakSkipped(*edit, seek);

            time = static_cast<double>(seek.count());
            accurate = true;
            backward = true;
          }
        }
      }

      // if input stream doesn't support ISeekTime, convert back to pts
      //! @todo
      //! After demuxer we add an offset to input pts so that displayed time and clock are
      //! increasing steadily. For seeking we need to determine the boundaries and offset
      //! of the desired segment. With the current approach calculated time may point
      //! to nirvana
      if (m_pInputStream->GetIPosTime() == nullptr)
        time -= m_State.time_offset/1000l;

      CLog::Log(LOGDEBUG, "demuxer seek to: {:f}", time);
      if (SeekDemuxer(time, backward, &start))
      {
        CLog::Log(LOGDEBUG, "demuxer seek to: {:f}, success", time);
        if(m_pSubtitleDemuxer)
        {
          if (!m_pSubtitleDemuxer->SeekTime(time, backward))
            CLog::Log(LOGDEBUG, "failed to seek subtitle demuxer: {:f}, success", time);
        }
        // dts after successful seek
        if (start == DVD_NOPTS_VALUE)
          start = DVD_MSEC_TO_TIME(time) - m_State.time_offset;

        m_State.dts = start;
        m_State.lastSeek = m_clock.GetAbsoluteClock();

        SeekBuffers(start, accurate, msg.GetSync());
      }
      else if (m_pDemuxer)
      {
        CLog::Log(LOGDEBUG, "VideoPlayer: seek failed or hit end of stream");
        // dts after successful seek
        if (start == DVD_NOPTS_VALUE)
          start = DVD_MSEC_TO_TIME(time) - m_State.time_offset;

        m_State.dts = start;

        FlushBuffers(start, false, true);
        if (m_playSpeed != DVD_PLAYSPEED_PAUSE)
        {
          SetPlaySpeed(DVD_PLAYSPEED_NORMAL);
        }
      }

      // set flag to indicate we have finished a seeking request
      if(!msg.GetTrickPlay())
      {
        m_processInfo->SeekFinished(0);
      }

      // dvd's will issue a HOP_CHANNEL that we need to skip
      if(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        m_dvd.state = DVDSTATE_SEEK;

      m_processInfo->SetStateSeeking(false);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SEEK_CHAPTER) &&
             m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK) == 0 &&
             m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER) == 0)
    {
      m_processInfo->SeekFinished(0);
      SetCaching(CACHESTATE_FLUSH);

      CDVDMsgPlayerSeekChapter& msg(*std::static_pointer_cast<CDVDMsgPlayerSeekChapter>(pMsg));
      double start = DVD_NOPTS_VALUE;
      int64_t offset = 0;
      int newChapter{std::max(1, msg.GetChapter())};
      bool inCut{false};
      bool seekDone{false};
      const int64_t beforeSeek = GetTime();

      const auto FinishChapterSeek = [this, &offset, &start, &newChapter, &seekDone, beforeSeek]()
      {
        SeekBuffers(start, true, true);
        if (start != DVD_NOPTS_VALUE)
        {
          const int64_t targetTime{
              m_Edl.GetTimeWithoutCuts(std::chrono::milliseconds(DVD_TIME_TO_MSEC(start))).count()};
          offset = targetTime - beforeSeek;
        }
        m_callback.OnPlayBackSeekChapter(newChapter);
        m_processInfo->SeekFinished(offset);
        seekDone = true;
      };

      // newChapter is kept in "visible" chapter numbering throughout (as reported by
      // GetChapter()/GetChapterCount()); it is translated to the demuxer/inputstream's own
      // chapter numbering via ToRawChapter() only at the point of calling into them.
      if (m_pDemuxer)
      {
        const bool forward{newChapter > GetChapter()};
        std::chrono::milliseconds position{m_pDemuxer->GetChapterPos(ToRawChapter(newChapter))};
        const int chapterCount{GetChapterCount()};
        auto inEdit{m_Edl.InEdit(position)};
        inCut = inEdit && inEdit.value()->action == EDL::Action::CUT;
        if (inCut)
        {
          const int step{forward ? 1 : -1};
          while (inCut && ((forward && newChapter < chapterCount) || (!forward && newChapter > 1)))
          {
            newChapter += step;
            position = m_pDemuxer->GetChapterPos(ToRawChapter(newChapter));
            inEdit = m_Edl.InEdit(position);
            inCut = inEdit && inEdit.value()->action == EDL::Action::CUT;
          }
        }

        if (inCut && newChapter == 1)
        {
          // If the first chapter is in an edit, we can't seek to it, so just seek to the end of the edit
          if (m_pDemuxer->SeekTime(static_cast<double>(inEdit.value()->end.count()), true, &start))
            FinishChapterSeek();
        }
        else if (!inCut)
        {
          if (m_pDemuxer->SeekChapter(ToRawChapter(newChapter), &start))
            FinishChapterSeek();
        }
      }
      if (!inCut && !seekDone && m_pInputStream)
      {
        CDVDInputStream::IChapter* pChapter = m_pInputStream->GetIChapter();
        if (pChapter)
        {
          const int rawChapter{ToRawChapter(newChapter)};
          if (pChapter->SeekChapter(rawChapter))
          {
            // IChapter::SeekChapter() has no startpts out param, unlike the demuxer's
            // SeekChapter()/SeekTime(), so approximate the landed position with the
            // chapter's nominal (raw) start instead of leaving start/offset at 0.
            start =
                DVD_MSEC_TO_TIME(static_cast<double>(pChapter->GetChapterPos(rawChapter).count()));
            FinishChapterSeek();
          }
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_RESET))
    {
      m_CurrentAudio.stream = NULL;
      m_CurrentVideo.stream = NULL;
      m_CurrentSubtitle.stream = NULL;

      // we need to reset the demuxer, probably because the streams have changed
      if(m_pDemuxer)
        m_pDemuxer->Reset();
      if(m_pSubtitleDemuxer)
        m_pSubtitleDemuxer->Reset();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_AUDIOSTREAM))
    {
      auto pMsg2 = std::static_pointer_cast<CDVDMsgPlayerSetAudioStream>(pMsg);

      SelectionStream& st = m_SelectionStreams.Get(StreamType::AUDIO, pMsg2->GetStreamId());
      if(st.source != STREAM_SOURCE_NONE)
      {
        OnStreamChange();
        if(st.source == STREAM_SOURCE_NAV && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
          if(pStream->SetActiveAudioStream(st.id))
          {
            m_dvd.iSelectedAudioStream = -1;
            CloseStream(m_CurrentAudio, false);
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = (int)GetUpdatedTime();
            mode.backward = true;
            mode.accurate = true;
            mode.trickplay = true;
            mode.sync = true;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
        else if (!st.IsCurrent(m_CurrentAudio))
        {
#if defined(HAVE_LIBBLURAY)
          if (STREAM_SOURCE_MASK(st.source) == STREAM_SOURCE_DEMUX && m_pDemuxer &&
              m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
          {
            CDemuxStream* stream = m_pDemuxer->GetStream(st.demuxerId, st.id);
            if (stream && std::static_pointer_cast<CDVDInputStreamBluray>(m_pInputStream)
                              ->SetActiveAudioStream(stream->dvdNavId))
              m_dvd.iSelectedAudioStream = stream->dvdNavId;
          }
#endif
          CloseStream(m_CurrentAudio, false);
          OpenStream(m_CurrentAudio, st.demuxerId, st.id, st.source);
          AdaptForcedSubtitles();

          CDVDMsgPlayerSeek::CMode mode;
          mode.time = (int)GetUpdatedTime();
          mode.backward = true;
          mode.accurate = true;
          mode.trickplay = true;
          mode.sync = true;
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_VIDEOSTREAM))
    {
      auto pMsg2 = std::static_pointer_cast<CDVDMsgPlayerSetVideoStream>(pMsg);

      SelectionStream& st = m_SelectionStreams.Get(StreamType::VIDEO, pMsg2->GetStreamId());
      if (st.source != STREAM_SOURCE_NONE)
      {
        OnStreamChange();
        if (st.source == STREAM_SOURCE_NAV && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
          if (pStream->SetAngle(st.id))
          {
            m_dvd.iSelectedVideoStream = st.id;

            CDVDMsgPlayerSeek::CMode mode;
            mode.time = (int)GetUpdatedTime();
            mode.backward = true;
            mode.accurate = true;
            mode.trickplay = true;
            mode.sync = true;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
        else if (!st.IsCurrent(m_CurrentVideo))
        {
          CloseStream(m_CurrentVideo, false);
          OpenStream(m_CurrentVideo, st.demuxerId, st.id, st.source);
          CDVDMsgPlayerSeek::CMode mode;
          mode.time = (int)GetUpdatedTime();
          mode.backward = true;
          mode.accurate = true;
          mode.trickplay = true;
          mode.sync = true;
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_SUBTITLESTREAM))
    {
      auto pMsg2 = std::static_pointer_cast<CDVDMsgPlayerSetSubtitleStream>(pMsg);

      SelectionStream& st = m_SelectionStreams.Get(StreamType::SUBTITLE, pMsg2->GetStreamId());
      if(st.source != STREAM_SOURCE_NONE)
      {
        if(st.source == STREAM_SOURCE_NAV && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
          if(pStream->SetActiveSubtitleStream(st.id))
          {
            m_dvd.iSelectedSPUStream = -1;
            CloseStream(m_CurrentSubtitle, false);
          }
        }
        else if (!st.IsCurrent(m_CurrentSubtitle) || m_CurrentSubtitle.demuxDisabled)
        {
#if defined(HAVE_LIBBLURAY)
          if (STREAM_SOURCE_MASK(st.source) == STREAM_SOURCE_DEMUX && m_pDemuxer &&
              m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
          {
            CDemuxStream* stream = m_pDemuxer->GetStream(st.demuxerId, st.id);
            if (stream && std::static_pointer_cast<CDVDInputStreamBluray>(m_pInputStream)
                              ->SetActiveSubtitleStream(stream->dvdNavId,
                                                        m_VideoPlayerVideo->IsSubtitleEnabled()))
              m_dvd.iSelectedSPUStream = stream->dvdNavId;
          }
#endif
          // a stream disabled in the demuxer is only enabled again by a reopen
          ReopenSubtitleStream(st);
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_SUBTITLESTREAM_VISIBLE))
    {
      bool isVisible = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;

      const auto& ss = m_SelectionStreams.Get(StreamType::SUBTITLE, GetSubtitle());
      const auto& as = m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream());

      // Image type subtitles (e.g. VOBSUB), ensure to have the stream opened to read overlays
      if (isVisible && StreamUtils::IsCodecSupportForcedOverlay(ss.codecId) &&
          m_CurrentSubtitle.id == -1)
      {
        SetSubtitle(GetSubtitle());
      }
      // A stream disabled in the demuxer when it was hidden is only enabled again by a reopen,
      // done right away so that a stream selection queued after this message still wins
      else if (isVisible && m_CurrentSubtitle.demuxDisabled)
      {
        ReopenSubtitleStream(ss);
      }

      // SetEnableStream only if not visible, when visible OpenStream already implied that stream is enabled
      if (!isVisible)
        SetEnableStream(m_CurrentSubtitle, false);

      SetSubtitleVisibleInternal(isVisible);

#if defined(HAVE_LIBBLURAY)
      if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
        std::static_pointer_cast<CDVDInputStreamBluray>(m_pInputStream)
            ->SetSubtitleVisible(isVisible);
#endif

      // Image type subtitles (e.g. VOBSUB) can support "forced" flag on overlays (images)
      // so you need to keep the stream open to parse "forced" flag on each image
      // since we leave the stream open by default, it is necessary to close it
      // if the language does not match the preferences.
      if (!isVisible && StreamUtils::IsCodecSupportForcedOverlay(ss.codecId) &&
          !ss.language.Matches(as.language))
      {
        CloseStream(m_CurrentSubtitle, false);
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_PROGRAM))
    {
      auto msg = std::static_pointer_cast<CDVDMsgInt>(pMsg);
      if (m_pDemuxer)
      {
        m_pDemuxer->SetProgram(msg->m_value);
        FlushBuffers(DVD_NOPTS_VALUE, false, true);
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_STATE))
    {
      SetCaching(CACHESTATE_FLUSH);

      auto pMsgPlayerSetState = std::static_pointer_cast<CDVDMsgPlayerSetState>(pMsg);

      if (std::shared_ptr<CDVDInputStream::IMenus> ptr = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream))
      {
        if(ptr->SetState(pMsgPlayerSetState->GetState()))
        {
          m_dvd.state = DVDSTATE_NORMAL;
          m_dvd.iDVDStillStartTime = {};
          m_dvd.iDVDStillTime = 0ms;
        }
      }

      m_processInfo->SeekFinished(0);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH))
    {
      // a Blu-ray playlist stop handled by NextStream() is queued before the streams are closed
      if (m_CurrentAudio.id >= 0 || m_CurrentVideo.id >= 0)
        FlushBuffers(DVD_NOPTS_VALUE, true, true);
      else
        m_VideoPlayerSubtitle->Flush();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      const auto msg = std::static_pointer_cast<CDVDMsgPlayerSetSpeed>(pMsg);
      const int speed = msg->GetSpeed();

      // correct our current clock, as it would start going wrong otherwise
      if (m_State.timestamp > 0)
      {
        double offset;
        offset = m_clock.GetAbsoluteClock() - m_State.timestamp;
        offset *= m_playSpeed / DVD_PLAYSPEED_NORMAL;
        offset = DVD_TIME_TO_MSEC(offset);
        if (offset > 1000)
          offset = 1000;
        if (offset < -1000)
          offset = -1000;
        m_State.time += offset;
        m_State.timeInFile += offset;
        m_State.timestamp = m_clock.GetAbsoluteClock();
        m_stateClock = GetCaughtUpClock();
      }

      const SpeedChangeNotifications notifications =
          GetSpeedChangeNotifications(m_playSpeed, speed, msg->IsTempo());

      if (notifications.resumed)
        m_callback.OnPlayBackResumed();

      if (notifications.speedChanged)
      {
        m_callback.OnPlayBackSpeedChanged(speed / DVD_PLAYSPEED_NORMAL);
        m_processInfo->SeekFinished(0);
      }

      if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER) && speed != m_playSpeed)
      {
        std::shared_ptr<CInputStreamPVRBase> pvrinputstream = std::static_pointer_cast<CInputStreamPVRBase>(m_pInputStream);
        pvrinputstream->Pause(speed == 0);
      }

      const bool isTempoSpeed = msg->IsTempo();
      assert(!(isTempoSpeed &&
               !m_processInfo->IsTempoAllowed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL)));

      const bool wasFFRW =
          (m_playSpeed != DVD_PLAYSPEED_NORMAL && m_playSpeed != DVD_PLAYSPEED_PAUSE &&
           !m_processInfo->IsTempoAllowed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL));

      // Seek when returning to normal 1.0x, tempo play or pause from FF/RW
      // back from RW: clock is not in sync with current pts
      // back from FF: fill the empty audio queue to avoid no audio
      // back to pause: realign the clock so frames buffered while paused are held
      if ((speed == DVD_PLAYSPEED_NORMAL || speed == DVD_PLAYSPEED_PAUSE || isTempoSpeed) &&
          wasFFRW)
      {
        double iTime = m_VideoPlayerVideo->GetCurrentPts();
        if (iTime == DVD_NOPTS_VALUE)
          iTime = m_clock.GetClock();
        iTime = (iTime + m_State.time_offset) / 1000;

        CDVDMsgPlayerSeek::CMode mode;
        mode.time = iTime;
        mode.backward = m_playSpeed < 0;
        mode.accurate = true;
        mode.trickplay = true;
        mode.sync = true;
        mode.restore = false;
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
      }

      if (isTempoSpeed)
        m_processInfo->SetTempo(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL);
      else
        m_processInfo->SetSpeed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL);

      m_processInfo->SetFrameAdvance(false);

      m_playSpeed = speed;

      m_caching = CACHESTATE_DONE;
      m_clock.SetSpeed(speed);
      m_VideoPlayerAudio->SetSpeed(speed);
      m_VideoPlayerVideo->SetSpeed(speed);
      m_streamPlayerSpeed = speed;
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_FRAME_ADVANCE))
    {
      if (m_playSpeed == DVD_PLAYSPEED_PAUSE)
      {
        int frames = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;
        double time = DVD_TIME_BASE / static_cast<double>(m_processInfo->GetVideoFps()) * frames;
        m_processInfo->SetFrameAdvance(true);
        m_clock.Advance(time);
      }
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_GUI_ACTION))
      OnAction(std::static_pointer_cast<CDVDMsgType<CAction>>(pMsg)->m_value);
    else if (pMsg->IsType(CDVDMsg::PLAYER_STARTED))
    {
      SStartMsg& msg = std::static_pointer_cast<CDVDMsgType<SStartMsg>>(pMsg)->m_value;
      if (msg.player == VideoPlayer_AUDIO)
      {
        m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
        m_CurrentAudio.cachetime = msg.cachetime;
        m_CurrentAudio.cachetotal = msg.cachetotal;
        m_CurrentAudio.starttime = msg.timestamp;
      }
      if (msg.player == VideoPlayer_VIDEO)
      {
        m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
        m_CurrentVideo.cachetime = msg.cachetime;
        m_CurrentVideo.cachetotal = msg.cachetotal;
        m_CurrentVideo.starttime = msg.timestamp;
        m_CurrentVideo.starttimePending = msg.timestampPending;
      }
      CLog::Log(LOGDEBUG, "CVideoPlayer::HandleMessages - player started {}", msg.player);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REPORT_STATE))
    {
      SStateMsg& msg = std::static_pointer_cast<CDVDMsgType<SStateMsg>>(pMsg)->m_value;
      if (msg.player == VideoPlayer_AUDIO)
      {
        m_CurrentAudio.syncState = msg.syncState;
      }
      if (msg.player == VideoPlayer_VIDEO)
      {
        m_CurrentVideo.syncState = msg.syncState;
      }
      CLog::Log(LOGDEBUG, "CVideoPlayer::HandleMessages - player {} reported state: {}", msg.player,
                msg.syncState);
    }
    else if (pMsg->IsType(CDVDMsg::SUBTITLE_ADDFILE))
    {
      int id = AddSubtitleFile(std::static_pointer_cast<CDVDMsgType<std::string>>(pMsg)->m_value);
      if (id >= 0)
      {
        SetSubtitle(id);
        SetSubtitleVisibleInternal(true);
      }
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg)->Wait(100ms, SYNCSOURCE_PLAYER))
        CLog::Log(LOGDEBUG, "CVideoPlayer - CDVDMsg::GENERAL_SYNCHRONIZE");
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_AUDIO_FORMAT_CHANGE))
    {
      HoldForAudioFormatChange();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_AVCHANGE))
    {
      CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
      CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
      CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
      IPlayerCallback *cb = &m_callback;
      m_outboundEvents->Submit([=]() {
        cb->OnAVChange();
      });
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_CONTENT_GEOMETRY))
    {
      const LiveGeometryUpdate update =
          std::static_pointer_cast<CDVDMsgType<LiveGeometryUpdate>>(pMsg)->m_value;
      IPlayerCallback* cb = &m_callback;
      m_outboundEvents->Submit([cb, update]() { cb->OnContentGeometryChanged(update); });
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_ABORT))
    {
      CLog::Log(LOGDEBUG, "CVideoPlayer - CDVDMsg::PLAYER_ABORT");
      m_bAbortRequest = true;
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_UPDATE_STREAM_DETAILS))
      m_updateStreamDetails = true;
  }
}

void CVideoPlayer::SetCaching(ECacheState state)
{
  if(state == CACHESTATE_FLUSH)
  {
    CacheInfo cache = GetCachingTimes();
    if (cache.valid)
      state = CACHESTATE_FULL;
    else
      state = CACHESTATE_INIT;
  }

  if(m_caching == state)
    return;

  CLog::Log(LOGDEBUG, "CVideoPlayer::SetCaching - caching state {}", state);
  if (state == CACHESTATE_FULL ||
      state == CACHESTATE_INIT)
  {
    m_clock.SetSpeed(DVD_PLAYSPEED_PAUSE);

    m_VideoPlayerAudio->SetSpeed(DVD_PLAYSPEED_PAUSE);
    m_VideoPlayerVideo->SetSpeed(DVD_PLAYSPEED_PAUSE);
    m_streamPlayerSpeed = DVD_PLAYSPEED_PAUSE;

    m_cachingTimer.Set(5000ms);
  }

  if (state == CACHESTATE_PLAY ||
     (state == CACHESTATE_DONE && m_caching != CACHESTATE_PLAY))
  {
    m_clock.SetSpeed(m_playSpeed);
    m_VideoPlayerAudio->SetSpeed(m_playSpeed);
    m_VideoPlayerVideo->SetSpeed(m_playSpeed);
    m_streamPlayerSpeed = m_playSpeed;
  }
  m_caching = state;

  m_clock.SetSpeedAdjust(0);
}

CVideoPlayer::SpeedChangeNotifications CVideoPlayer::GetSpeedChangeNotifications(int previousSpeed,
                                                                                 int newSpeed,
                                                                                 bool isTempo)
{
  SpeedChangeNotifications notifications;

  const bool wasPaused = (previousSpeed == DVD_PLAYSPEED_PAUSE);
  const bool unpausedToNormal = wasPaused && (newSpeed == DVD_PLAYSPEED_NORMAL || isTempo);

  if (wasPaused && newSpeed != DVD_PLAYSPEED_PAUSE && !unpausedToNormal)
    notifications.resumed = true;

  if (newSpeed != DVD_PLAYSPEED_PAUSE && newSpeed != previousSpeed && !unpausedToNormal)
    notifications.speedChanged = true;

  return notifications;
}

void CVideoPlayer::SetPlaySpeed(int speed)
{
  if (IsPlaying())
  {
    CDVDMsgPlayerSetSpeed::SpeedParams params = { speed, false };
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSetSpeed>(params));
  }
  else
  {
    m_playSpeed = speed;
    m_streamPlayerSpeed = speed;
  }
}

bool CVideoPlayer::CanPause() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.canpause;
}

void CVideoPlayer::Pause()
{
  // toggle between pause and normal speed
  if (m_processInfo->GetNewSpeed() == 0)
  {
    SetSpeed(1);
  }
  else
  {
    SetSpeed(0);
  }
}

bool CVideoPlayer::HasVideo() const
{
  return m_HasVideo;
}

bool CVideoPlayer::HasAudio() const
{
  return m_HasAudio;
}

bool CVideoPlayer::HasRDS() const
{
  return m_CurrentRadioRDS.id >= 0;
}

bool CVideoPlayer::HasID3() const
{
  return m_CurrentAudioID3.id >= 0;
}

bool CVideoPlayer::IsPassthrough() const
{
  return m_VideoPlayerAudio->IsPassthrough();
}

bool CVideoPlayer::CanSeek() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.canseek;
}

void CVideoPlayer::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  const SeekStep step = bLargeStep ? SeekStep::LARGE : SeekStep::NORMAL;
  SeekToNearestTarget(bPlus ? Direction::FORWARD : Direction::BACKWARD, step,
                      step == SeekStep::LARGE && bChapterOverride, false);
}

void CVideoPlayer::SeekChapterOrSceneOrBigStep(Direction direction)
{
  SeekToNearestTarget(direction, SeekStep::LARGE, true, true);
}

void CVideoPlayer::SeekToNearestTarget(Direction direction,
                                       SeekStep step,
                                       bool includeChapters,
                                       bool includeScenes)
{
  if (!m_State.canseek)
    return;

  const int64_t time = GetTime();

  std::vector<SeekCandidate> candidates;
  if (includeChapters)
  {
    if (auto candidate = GetChapterSeekCandidate(time, direction); candidate.has_value())
      candidates.push_back(std::move(*candidate));
    if (auto candidate = GetBookmarkSeekCandidate(time, direction); candidate.has_value())
      candidates.push_back(std::move(*candidate));
  }
  if (includeScenes)
  {
    if (auto candidate = GetSceneSeekCandidate(time, direction); candidate.has_value())
      candidates.push_back(std::move(*candidate));
  }

  if (!candidates.empty())
  {
    auto bestCandidateIt = std::ranges::min_element(candidates, std::less<>{},
                                                    [time](const CVideoPlayer::SeekCandidate& c)
                                                    { return std::abs(c.targetTime - time); });
    if (bestCandidateIt != candidates.end())
    {
      bestCandidateIt->action();
      return;
    }
  }

  if (auto candidate = GetTimeOrPercentSeekCandidate(time, direction, step); candidate.has_value())
    candidate->action();
}

void CVideoPlayer::ExecuteTimeSeek(int64_t target, Direction direction, bool accurate)
{
  const int64_t time = GetTime();
  CDVDMsgPlayerSeek::CMode mode;
  mode.time = target;
  mode.backward = direction == Direction::BACKWARD;
  mode.accurate = accurate;
  mode.restore = true;
  mode.trickplay = false;
  mode.sync = true;
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
  SynchronizeDemuxer();
  if (target < 0)
    target = 0;
  m_callback.OnPlayBackSeek(target, target - time);
}

int64_t CVideoPlayer::CalcTimeOrPercentSeekTarget(int64_t time,
                                                  int64_t maxTime,
                                                  Direction direction,
                                                  SeekStep step)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();

  if (advancedSettings == nullptr)
    return time;

  // Calculate a time based jump
  auto fnTimeDelta = [&advancedSettings, step, direction]()
  {
    int64_t delta = 0;
    if (step == SeekStep::LARGE)
      delta = direction == Direction::FORWARD ? advancedSettings->m_videoTimeSeekForwardBig
                                              : advancedSettings->m_videoTimeSeekBackwardBig;
    else
      delta = direction == Direction::FORWARD ? advancedSettings->m_videoTimeSeekForward
                                              : advancedSettings->m_videoTimeSeekBackward;
    return delta * 1000;
  };

  // Calculate a percentage based jump
  auto fnPercentDelta = [&advancedSettings, step, direction, maxTime]()
  {
    int percent = 0;
    if (step == SeekStep::LARGE)
      percent = direction == Direction::FORWARD ? advancedSettings->m_videoPercentSeekForwardBig
                                                : advancedSettings->m_videoPercentSeekBackwardBig;
    else
      percent = direction == Direction::FORWARD ? advancedSettings->m_videoPercentSeekForward
                                                : advancedSettings->m_videoPercentSeekBackward;
    return maxTime * percent / 100;
  };

  int64_t delta = 0;

  if (!advancedSettings->m_videoSmoothPercentToTimeSeeking &&
      advancedSettings->m_videoUseTimeSeeking &&
      maxTime > 2000 * advancedSettings->m_videoTimeSeekForwardBig)
  {
    delta = fnTimeDelta();
  }
  else if (!advancedSettings->m_videoSmoothPercentToTimeSeeking)
  {
    delta = fnPercentDelta();
  }
  else
  {
    const int64_t percentDelta = fnPercentDelta();
    const int64_t timeDelta = fnTimeDelta();

    delta = direction == Direction::FORWARD ? std::min(percentDelta, timeDelta)
                                            : std::max(percentDelta, timeDelta);
  }

  return time + delta;
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetTimeOrPercentSeekCandidate(
    int64_t time, Direction direction, SeekStep step)
{
  const int64_t target =
      CalcTimeOrPercentSeekTarget(time, m_processInfo->GetMaxTime(), direction, step);

  return SeekCandidate{target, [this, target, time, direction]()
                       {
                         if (g_application.CurrentFileItem().IsStack() &&
                             (target > m_processInfo->GetMaxTime() || target < 0))
                         {
                           g_application.SeekTime((target - time) * 0.001 +
                                                  g_application.GetTime());
                           return;
                         }
                         ExecuteTimeSeek(target, direction, false);
                       }};
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetChapterSeekCandidate(
    int64_t time, Direction direction)
{
  const int chapter = GetChapter();

  const bool hasValidChapters = GetChapterCount() > 1 && chapter > 0;
  if (!hasValidChapters)
    return std::nullopt;

  const int targetChapter = direction == Direction::BACKWARD ? GetPreviousChapter() : chapter + 1;
  const std::optional<std::chrono::milliseconds> tsChapter = GetChapterPosMs(targetChapter);

  if (!tsChapter.has_value())
    return std::nullopt;

  const int64_t chapterTime = tsChapter.value().count();
  return SeekCandidate{chapterTime, [this, targetChapter]() { SeekChapter(targetChapter); }};
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetBookmarkSeekCandidate(
    int64_t time, Direction direction)
{
  if (!HasBookmarks())
    return std::nullopt;

  const std::chrono::milliseconds ts{time};
  const std::optional<std::chrono::milliseconds> tsBookmark =
      direction == Direction::BACKWARD ? GetBookmarkPos(GetPreviousBookmark(ts))
                                       : GetBookmarkPos(GetNextBookmark(ts));
  if (!tsBookmark.has_value())
    return std::nullopt;

  const int64_t bookmarkTime = tsBookmark.value().count();
  return SeekCandidate{bookmarkTime, [this, bookmarkTime, direction]()
                       { ExecuteTimeSeek(bookmarkTime, direction, true); }};
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetSceneSeekCandidate(int64_t time,
                                                                               Direction direction)
{
  if (!m_Edl.HasSceneMarker())
    return std::nullopt;

  /*
   * There is a 5 second grace period applied when seeking for scenes backwards. If there is no
   * grace period applied it is impossible to go backwards past a scene marker.
   * Forwards, a 1 second grace period is needed because the time reported right after the
   * inaccurate seek to a scene marker is slightly before it, which would select it again.
   */
  auto clock = std::chrono::milliseconds(time);
  if (direction == Direction::BACKWARD && clock > 5s) // 5 seconds
    clock -= 5s;
  else if (direction == Direction::FORWARD)
    clock += 1s;

  const std::optional<std::chrono::milliseconds> sceneMarker =
      m_Edl.GetNextSceneMarker(direction, clock);
  if (!sceneMarker)
    return std::nullopt;

  // Scene markers are raw times, the other candidates are compared without cuts.
  const int64_t sceneTime = sceneMarker.value().count();
  return SeekCandidate{m_Edl.GetTimeWithoutCuts(sceneMarker.value()).count(),
                       [this, sceneTime, direction]()
                       {
                         /*
                          * Seeking is flushed and inaccurate, just like Seek()
                          */
                         CDVDMsgPlayerSeek::CMode mode;
                         mode.time = sceneTime;
                         mode.backward = direction == Direction::BACKWARD;
                         mode.accurate = false;
                         mode.restore = false;
                         mode.trickplay = false;
                         mode.sync = true;

                         m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
                         SynchronizeDemuxer();
                       }};
}

bool CVideoPlayer::SeekScene(Direction seekDirection)
{
  const std::optional<SeekCandidate> candidate = GetSceneSeekCandidate(GetTime(), seekDirection);
  if (!candidate)
    return false;

  candidate->action();
  return true;
}

void CVideoPlayer::GetGeneralInfo(std::string& strGeneralInfo)
{
  if (!m_bStop)
  {
    double apts = m_VideoPlayerAudio->GetCurrentPts();
    double vpts = m_VideoPlayerVideo->GetCurrentPts();
    double dDiff = 0;

    if (apts != DVD_NOPTS_VALUE && vpts != DVD_NOPTS_VALUE)
      dDiff = (apts - vpts) / DVD_TIME_BASE;

    std::string strBuf;
    std::unique_lock lock(m_StateSection);
    if (m_State.cache_bytes >= 0)
    {
      strBuf += StringUtils::Format("forward: {} / {:2.0f}% / {:6.3f}s / {:.3f}%",
                                    StringUtils::SizeToString(m_State.cache_bytes),
                                    m_State.cache_level * 100.0, m_State.cache_time,
                                    m_State.cache_offset * 100.0);
    }

    strGeneralInfo = StringUtils::Format("Player: a/v:{: 6.3f}, {}", dDiff, strBuf);
  }
}

void CVideoPlayer::SeekPercentage(float iPercent)
{
  int64_t iTotalTime = m_processInfo->GetMaxTime();

  if (!iTotalTime)
    return;

  SeekTime((int64_t)(iTotalTime * iPercent / 100));
}

float CVideoPlayer::GetPercentage()
{
  int64_t iTotalTime = m_processInfo->GetMaxTime();

  if (!iTotalTime)
    return 0.0f;

  return GetTime() * 100 / (float)iTotalTime;
}

float CVideoPlayer::GetCachePercentage() const
{
  std::unique_lock lock(m_StateSection);
  return (float) (m_State.cache_offset * 100); // NOTE: Percentage returned is relative
}

void CVideoPlayer::SetAVDelay(float fValue)
{
  m_processInfo->GetVideoSettingsLocked().SetAudioDelay(fValue);
  m_renderManager.SetDelay(static_cast<int>(fValue * 1000.0f));
}

float CVideoPlayer::GetAVDelay()
{
  return static_cast<float>(m_renderManager.GetDelay()) / 1000.0f;
}

void CVideoPlayer::SetSubTitleDelay(float fValue)
{
  m_processInfo->GetVideoSettingsLocked().SetSubtitleDelay(fValue);
  if (auto session = Platform())
    return session->SetSubTitleDelay(fValue);
  m_VideoPlayerVideo->SetSubtitleDelay(static_cast<double>(-fValue) * DVD_TIME_BASE);
}

float CVideoPlayer::GetSubTitleDelay()
{
  if (Platform())
    return m_processInfo->GetVideoSettings().m_SubtitleDelay;
  return (float) -m_VideoPlayerVideo->GetSubtitleDelay() / DVD_TIME_BASE;
}

bool CVideoPlayer::GetSubtitleVisible() const
{
  if (auto session = Platform())
    return session->GetTracks().subtitleVisible;
  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
    return pStream->IsSubtitleStreamEnabled();
  }

  return m_VideoPlayerVideo->IsSubtitleEnabled();
}

void CVideoPlayer::SetSubtitleVisible(bool bVisible)
{
  m_messenger.Put(
      std::make_shared<CDVDMsgBool>(CDVDMsg::PLAYER_SET_SUBTITLESTREAM_VISIBLE, bVisible));
  m_processInfo->GetVideoSettingsLocked().SetSubtitleVisible(bVisible);
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged{
          .streams = AnnouncedStreams(), .subtitleEnabled = bVisible}});
}

void CVideoPlayer::SetEnableStream(CCurrentStream& current, bool isEnabled)
{
  // Guard against stale stream IDs reaching the demuxer after a stream
  // change. CloseStream() calls this method with stream identification coming
  // from m_Current* members that may belong to a previous demuxer session.
  // m_SelectionStreams mirrors the current demuxer's state, so a stale stream
  // from a prior session won't be found and EnableStream() won't be called.
  if (m_pDemuxer && STREAM_SOURCE_MASK(current.source) == STREAM_SOURCE_DEMUX &&
      m_SelectionStreams.Contains(current.type, current.source, current.demuxerId, current.id))
  {
    // Only a demuxer that really supports it stops delivering a disabled stream. Others
    // (e.g. ffmpeg) ignore the request and keep delivering, so there is nothing to reopen later.
    if (m_pDemuxer->EnableStream(current.demuxerId, current.id, isEnabled))
      current.demuxDisabled = !isEnabled;
  }
}

void CVideoPlayer::SetSubtitleVisibleInternal(bool bVisible)
{
  m_VideoPlayerVideo->EnableSubtitle(bVisible);

  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
    std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream)->EnableSubtitleStream(bVisible);

  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
}

void CVideoPlayer::ReopenSubtitleStream(const SelectionStream& stream)
{
  CloseStream(m_CurrentSubtitle, false);
  const bool opened{OpenStream(m_CurrentSubtitle, stream.demuxerId, stream.id, stream.source)};

  // For embedded subtitles the demuxer is ahead of playback (AV buffers
  // are full), so the subtitle packets for the current playback time have
  // already been read and discarded. Read them again, without interrupting
  // playback if possible, otherwise seek back to the current time like
  // audio stream switching does.
  // A seek already queued re-reads them as well and must not be overridden.
  if (opened && STREAM_SOURCE_MASK(stream.source) == STREAM_SOURCE_DEMUX &&
      m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK) == 0 &&
      m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER) == 0 && !RereadSubtitleData())
  {
    CDVDMsgPlayerSeek::CMode mode;
    mode.time = static_cast<double>(GetUpdatedTime());
    mode.backward = true;
    mode.accurate = true;
    mode.trickplay = true;
    mode.sync = true;
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
  }
}

bool CVideoPlayer::RereadSubtitleData()
{
  // Seeks the demuxer back on its own. The stream players keep their data, the packets
  // the demuxer replays for them are dropped in Process(). Only for a file, other inputs
  // seek in their own way and may reset the demuxer or restart the timeline. Not while
  // fast-forwarding or rewinding, the demuxer discards frames there. The player time
  // has to be the demuxer time. Returns false if not done, the player has to seek then.
  const bool ffrw{
      m_playSpeed != DVD_PLAYSPEED_NORMAL && m_playSpeed != DVD_PLAYSPEED_PAUSE &&
      !m_processInfo->IsTempoAllowed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL)};
  if (ffrw || m_offset_pts != 0.0 || !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_FILE))
    return false;

  // Replayed packets are found by dts, the demuxer has to be ahead of the clock
  const double clock{GetCaughtUpClock()};
  for (const CCurrentStream* current : {&m_CurrentAudio, &m_CurrentVideo})
  {
    if (current->id >= 0 && (current->dts == DVD_NOPTS_VALUE || current->dts < clock))
      return false;
  }

  // The playback time has EDL cuts removed, the demuxer time hasn't
  const std::chrono::milliseconds time{
      m_Edl.GetTimeAfterRestoringCuts(std::chrono::milliseconds{GetUpdatedTime()})};

  if (!m_pDemuxer->SeekTime(static_cast<double>(time.count()), true))
    return false;

  m_CurrentAudio.replaying = m_CurrentAudio.id >= 0;
  m_CurrentVideo.replaying = m_CurrentVideo.id >= 0;

  CLog::LogF(LOGDEBUG, "re-reading subtitle data from demuxer time {}", time.count());
  return true;
}

void CVideoPlayer::SetSubtitleVerticalPosition(int value, bool save)
{
  m_processInfo->GetVideoSettingsLocked().SetSubtitleVerticalPosition(value, save);
  if (auto session = Platform())
    return session->SetSubtitleVerticalPosition(value, save);
  m_renderManager.SetSubtitleVerticalPosition(value, save);
}

std::shared_ptr<TextCacheStruct_t> CVideoPlayer::GetTeletextCache()
{
  if (m_CurrentTeletext.id < 0)
    return nullptr;

  return m_VideoPlayerTeletext->GetTeletextCache();
}

bool CVideoPlayer::HasTeletextCache() const
{
  return m_CurrentTeletext.id >= 0;
}

void CVideoPlayer::LoadPage(int p, int sp, unsigned char* buffer)
{
  if (m_CurrentTeletext.id < 0)
      return;

  return m_VideoPlayerTeletext->LoadPage(p, sp, buffer);
}

void CVideoPlayer::SeekTime(int64_t iTime)
{
  int64_t seekOffset = iTime - GetTime();

  CDVDMsgPlayerSeek::CMode mode;
  mode.time = static_cast<double>(iTime);
  mode.backward = true;
  mode.accurate = true;
  mode.trickplay = false;
  mode.sync = true;

  m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
  SynchronizeDemuxer();
  m_callback.OnPlayBackSeek(iTime, seekOffset);
  m_processInfo->SeekFinished(seekOffset);
}

bool CVideoPlayer::SeekTimeRelative(int64_t iTime)
{
  int64_t abstime = GetTime() + iTime;

  // if the file has EDL cuts we can't rely on m_clock for relative seeks
  // EDL cuts remove time from the original file, hence we might seek to
  // positions too far from the current m_clock position. Seek to absolute
  // time instead
  if (m_Edl.HasCuts())
  {
    SeekTime(abstime);
    return true;
  }

  CDVDMsgPlayerSeek::CMode mode;
  mode.time = (int)iTime;
  mode.relative = true;
  mode.backward = (iTime < 0) ? true : false;
  mode.accurate = false;
  mode.trickplay = false;
  mode.sync = true;

  m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
  m_processInfo->SetStateSeeking(true);

  m_callback.OnPlayBackSeek(abstime, iTime);
  m_processInfo->SeekFinished(iTime);
  return true;
}

// return the time in milliseconds
int64_t CVideoPlayer::GetTime() const
{
  std::unique_lock lock(m_StateSection);
  return llrint(m_State.time);
}

void CVideoPlayer::SetSpeed(float speed)
{
  if (speed != 0.0f && speed != 1.0f && Platform())
    return;
  // can't rewind in menu as seeking isn't possible
  // forward is fine
  if (speed < 0 && IsInMenu())
    return;

  if (!CanSeek() && !CanPause())
    return;

  int iSpeed = static_cast<int>(speed * DVD_PLAYSPEED_NORMAL);

  if (!CanSeek())
  {
    if ((iSpeed != DVD_PLAYSPEED_NORMAL) && (iSpeed != DVD_PLAYSPEED_PAUSE))
      return;
  }

  float currentSpeed = m_processInfo->GetNewSpeed();
  m_processInfo->SetNewSpeed(speed);
  if (iSpeed != currentSpeed)
  {
    if (iSpeed == DVD_PLAYSPEED_NORMAL)
      m_callback.OnPlayBackResumed();
    else if (iSpeed == DVD_PLAYSPEED_PAUSE)
      m_callback.OnPlayBackPaused();

    if (iSpeed == DVD_PLAYSPEED_NORMAL)
    {
      float currentTempo = m_processInfo->GetNewTempo();
      if (currentTempo != 1.0f)
      {
        SetTempo(currentTempo);
        return;
      }
    }
    SetPlaySpeed(iSpeed);
  }
}

void CVideoPlayer::SetTempo(float tempo)
{
  tempo = floor(tempo * 100.0f + 0.5f) / 100.0f;
  if (m_processInfo->IsTempoAllowed(tempo))
  {
    int speed = tempo * DVD_PLAYSPEED_NORMAL;
    CDVDMsgPlayerSetSpeed::SpeedParams params = { speed, true };
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSetSpeed>(params));

    m_processInfo->SetNewTempo(tempo);
  }
}

void CVideoPlayer::FrameAdvance(int frames)
{
  float currentSpeed = m_processInfo->GetNewSpeed();
  if (currentSpeed != DVD_PLAYSPEED_PAUSE)
    return;

  m_messenger.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_FRAME_ADVANCE, frames));
}

bool CVideoPlayer::SupportsTempo() const
{
  return m_State.cantempo;
}

bool CVideoPlayer::OpenStream(CCurrentStream& current, int64_t demuxerId, int iStream, int source, bool reset /*= true*/)
{
  CDemuxStream* stream = NULL;
  CDVDStreamInfo hint;

  // CloseFile() is waiting for this thread
  if (m_bStop)
    return false;

  CLog::Log(LOGINFO, "Opening stream: {} source: {}", iStream, source);

  if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_DEMUX_SUB)
  {
    int index = m_SelectionStreams.TypeIndexOf(current.type, source, demuxerId, iStream);
    if (index < 0)
      return false;
    const SelectionStream& st = m_SelectionStreams.Get(current.type, index);

    CLog::Log(LOGINFO, "Opening Subtitle file: {}", CURL::GetRedacted(st.filename));
    m_pSubtitleDemuxer.reset();
    const auto demux = m_subtitleDemuxerMap.find(demuxerId);
    if (demux == m_subtitleDemuxerMap.end())
    {
      CLog::Log(LOGINFO, "No demuxer found for file {}", CURL::GetRedacted(st.filename));
      return false;
    }

    m_pSubtitleDemuxer = demux->second;

    double pts = m_VideoPlayerVideo->GetCurrentPts();
    if(pts == DVD_NOPTS_VALUE)
      pts = m_CurrentVideo.dts;
    if(pts == DVD_NOPTS_VALUE)
      pts = 0;
    pts += m_offset_pts;
    if (!m_pSubtitleDemuxer->SeekTime((int)(1000.0 * pts / (double)DVD_TIME_BASE)))
      CLog::Log(LOGDEBUG, "{} - failed to start subtitle demuxing from: {:f}", __FUNCTION__, pts);
    stream = m_pSubtitleDemuxer->GetStream(demuxerId, iStream);
    if(!stream || stream->disabled)
      return false;

    m_pSubtitleDemuxer->EnableStream(demuxerId, iStream, true);

    hint.Assign(*stream, true);
  }
  else if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_TEXT)
  {
    int index = m_SelectionStreams.TypeIndexOf(current.type, source, demuxerId, iStream);
    if(index < 0)
      return false;

    hint.Clear();
    hint.filename = m_SelectionStreams.Get(current.type, index).filename;
    hint.fpsscale = m_CurrentVideo.hint.fpsscale;
    hint.fpsrate  = m_CurrentVideo.hint.fpsrate;
  }
  else if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_DEMUX)
  {
    if(!m_pDemuxer)
      return false;

    m_pDemuxer->OpenStream(demuxerId, iStream);

    stream = m_pDemuxer->GetStream(demuxerId, iStream);
    if (!stream || stream->disabled)
      return false;

    hint.Assign(*stream, true);

    if(m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
      hint.filename = "dvd";
  }
  else if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_VIDEOMUX)
  {
    if(!m_pCCDemuxer)
      return false;

    stream = m_pCCDemuxer->GetStream(iStream);
    if(!stream || stream->disabled)
      return false;

    hint.Assign(*stream, false);
  }

  bool res;
  switch(current.type)
  {
    case StreamType::AUDIO:
      res = OpenAudioStream(hint, reset);
      break;
    case StreamType::VIDEO:
      res = OpenVideoStream(hint, reset);
      // Set the m_bFullScreenVideo flag now, before streamsReady, so the
      // renderer's Configure() sees a valid viewport via GetViewWindow().
      // The WINDOW_FULLSCREEN_VIDEO skin activation is deferred to
      // HandlePlaySpeed after streamsReady.
      if (res && m_playerOptions.fullscreen &&
          !CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo())
      {
        auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
        // Not waited for past CloseFile(), as in OpenVideoStream()
        gfx.SetFullScreenVideo(true, &GetStopEvent());
        const CRect view = gfx.GetViewWindow();
        CLog::Log(LOGDEBUG,
                  "CVideoPlayer::OpenStream: m_bFullScreenVideo set pre-Configure, "
                  "viewport {:.0f}x{:.0f}",
                  view.Width(), view.Height());
      }
      break;
    case StreamType::SUBTITLE:
      // A PGS palette carries no colorimetry of its own; it is authored to
      // match the video stream it accompanies, per BD-ROM Part 3.
      if (hint.codec == AV_CODEC_ID_HDMV_PGS_SUBTITLE)
      {
        hint.colorSpace = m_CurrentVideo.hint.colorSpace;
        hint.colorPrimaries = m_CurrentVideo.hint.colorPrimaries;
        hint.colorTransferCharacteristic = m_CurrentVideo.hint.colorTransferCharacteristic;
      }
      res = OpenSubtitleStream(hint);
      break;
    case StreamType::TELETEXT:
      res = OpenTeletextStream(hint);
      break;
    case StreamType::RADIO_RDS:
      res = OpenRadioRDSStream(hint);
      break;
    case StreamType::AUDIO_ID3:
      res = OpenAudioID3Stream(hint);
      break;
    default:
      res = false;
      break;
  }

  if (res)
  {
    int oldId = current.id;
    current.id = iStream;
    current.demuxerId = demuxerId;
    current.source = source;
    current.demuxDisabled = false;
    current.replaying = false;
    current.hint = hint;
    current.stream = (void*)stream;
    current.lastdts = DVD_NOPTS_VALUE;
    if (oldId >= 0 && current.avsync != CCurrentStream::AV_SYNC_FORCE)
      current.avsync = CCurrentStream::AV_SYNC_CHECK;
    if(stream)
      current.changes = stream->changes;
  }
  else
  {
    if (stream && !m_bStop)
    {
      /* mark stream as disabled, to disallow further attempts*/
      CLog::Log(LOGWARNING, "{} - Unsupported stream {}. Stream disabled.", __FUNCTION__,
                stream->uniqueId);
      stream->disabled = true;

      CCurrentStream failedStream = current;
      failedStream.id = iStream;
      failedStream.demuxerId = demuxerId;
      failedStream.source = source;
      SetEnableStream(failedStream, false);
    }
  }

  UpdateContentState();
  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();

  return res;
}

bool CVideoPlayer::OpenAudioStream(CDVDStreamInfo& hint, bool reset)
{
  m_syncStartPtsWait.reset();
  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentAudio.player);
  if(player == nullptr)
    return false;

  if(m_CurrentAudio.id < 0 ||
     m_CurrentAudio.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;

    SendPresentationState(*player);

    static_cast<IDVDStreamPlayerAudio*>(player)->SetSpeed(m_streamPlayerSpeed);
    m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_STARTING;
    m_CurrentAudio.packets = 0;
  }
  else if (reset)
    player->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_RESET), 0);

  m_HasAudio = true;

  static_cast<IDVDStreamPlayerAudio*>(player)->SendMessage(
      std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_REQUEST_STATE), 1);

  return true;
}

bool CVideoPlayer::OpenVideoStream(CDVDStreamInfo& hint, bool reset)
{
  m_syncStartPtsWait.reset();
  m_CurrentVideo.starttimePending = false;
  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    /* set aspect ratio as requested by navigator for dvd's */
    float aspect = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream)->GetVideoAspectRatio();
    if (aspect != 0.0f)
    {
      hint.aspect = static_cast<double>(aspect);
      hint.forced_aspect = true;
    }
    hint.dvd = true;
  }
  else if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
  {
    // set framerate if not set by demuxer
    if (hint.fpsrate == 0 || hint.fpsscale == 0)
    {
      int fpsidx = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_PVRPLAYBACK_FPS);
      if (fpsidx == 1)
      {
        hint.fpsscale = 1000;
        hint.fpsrate = 50000;
      }
      else if (fpsidx == 2)
      {
        hint.fpsscale = 1001;
        hint.fpsrate = 60000;
      }
    }
  }

  std::shared_ptr<CDVDInputStream::IMenus> pMenus = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);
  if(pMenus && pMenus->IsInMenu())
    hint.stills = true;

  if (hint.stereo_mode.empty())
  {
    CGUIComponent *gui = CServiceBroker::GetGUI();
    if (gui != nullptr)
    {
      const CStereoscopicsManager &stereoscopicsManager = gui->GetStereoscopicsManager();
      hint.stereo_mode = stereoscopicsManager.DetectStereoModeByString(m_item.GetDynPath());
    }
  }

  if (hint.flags & AV_DISPOSITION_ATTACHED_PIC)
    return false;

  // set desired refresh rate
  if (m_CurrentVideo.id < 0 && m_playerOptions.fullscreen &&
      CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot() && hint.fpsrate != 0 &&
      hint.fpsscale != 0)
  {
    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF)
    {
      const double framerate = DVD_TIME_BASE / CDVDCodecUtils::NormalizeFrameduration(
                                                   (double)DVD_TIME_BASE * hint.fpsscale /
                                                   (hint.fpsrate * (hint.interlaced ? 2 : 1)));

      RESOLUTION res = CResolutionUtils::ChooseBestResolution(static_cast<float>(framerate), hint.width, hint.height, !hint.stereo_mode.empty());
      // CloseFile() blocks the app thread in StopThread(), don't wait for it past that
      CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(res, false,
                                                                         &GetStopEvent());
      if (m_bStop)
        return false;
      m_renderManager.TriggerUpdateResolution(framerate, hint.width, hint.height, hint.stereo_mode);
    }
  }

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentVideo.player);
  if(player == nullptr)
    return false;

  if(m_CurrentVideo.id < 0 ||
     m_CurrentVideo.hint != hint)
  {
    if (hint.codec == AV_CODEC_ID_MPEG2VIDEO || hint.codec == AV_CODEC_ID_H264)
      m_pCCDemuxer.reset();

    if (!player->OpenStream(hint))
      return false;

    SendPresentationState(*player);

    // look for any EDL files
    m_Edl.Clear();
    float fFramesPerSecond = 0.0f;
    if (m_CurrentVideo.hint.fpsscale > 0.0f)
      fFramesPerSecond = static_cast<float>(m_CurrentVideo.hint.fpsrate) / static_cast<float>(m_CurrentVideo.hint.fpsscale);
    m_Edl.ReadEditDecisionLists(m_item, fFramesPerSecond, GetSourceStreamLength());
    CServiceBroker::GetDataCacheCore().SetEditList(m_Edl.GetEditList());
    CServiceBroker::GetDataCacheCore().SetFileEdits(
        m_Edl.AreEpisodesCut() ? m_Edl.GetRawEditList() : std::vector<EDL::Edit>{},
        GetSourceStreamLength());
    CServiceBroker::GetDataCacheCore().SetCuts(m_Edl.GetCutMarkers());
    CServiceBroker::GetDataCacheCore().SetSceneMarkers(m_Edl.GetSceneMarkers());

    VECBOOKMARKS bm;
    if (CBookmark::GetBookmarksForFile(m_item.GetDynPath(), bm, {CBookmark::STANDARD}))
    {
      std::vector<std::chrono::milliseconds> pos = CBookmark::BookmarksToPositions(bm);
      SetBookmarks(pos);
    }

    static_cast<IDVDStreamPlayerVideo*>(player)->SetSpeed(m_streamPlayerSpeed);
    m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_STARTING;
    m_CurrentVideo.packets = 0;
  }
  else if (reset)
    player->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_RESET), 0);

  m_HasVideo = true;

  static_cast<IDVDStreamPlayerVideo*>(player)->SendMessage(
      std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_REQUEST_STATE), 1);

  // open CC demuxer if video is mpeg2
  if ((hint.codec == AV_CODEC_ID_MPEG2VIDEO || hint.codec == AV_CODEC_ID_H264) && !m_pCCDemuxer)
  {
    m_pCCDemuxer = std::make_unique<CDVDDemuxCC>(hint.codec, hint.extradata.GetData(),
                                                 static_cast<int>(hint.extradata.GetSize()));
    m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_VIDEOMUX);
  }

  return true;
}

bool CVideoPlayer::OpenSubtitleStream(const CDVDStreamInfo& hint)
{
  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentSubtitle.player);
  if(player == nullptr)
    return false;

  if(m_CurrentSubtitle.id < 0 ||
     m_CurrentSubtitle.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

void CVideoPlayer::AdaptForcedSubtitles()
{
  SelectionStream ss = m_SelectionStreams.Get(StreamType::SUBTITLE, GetSubtitle());
  if (ss.flags & StreamFlags::FLAG_FORCED)
  {
    SelectionStream as = m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream());
    bool isVisible = false;
    for (const auto& stream : m_SelectionStreams.Get(StreamType::SUBTITLE))
    {
      if (stream.flags & StreamFlags::FLAG_FORCED && stream.language.Matches(as.language))
      {
        if (OpenStream(m_CurrentSubtitle, stream.demuxerId, stream.id, stream.source))
        {
          isVisible = true;
          break;
        }
      }
    }
    // SetEnableStream only if not visible, when visible OpenStream already implied that stream is enabled
    if (!isVisible)
      SetEnableStream(m_CurrentSubtitle, false);

    SetSubtitleVisibleInternal(isVisible);
  }
}

bool CVideoPlayer::OpenTeletextStream(CDVDStreamInfo& hint)
{
  if (!m_VideoPlayerTeletext->CheckStream(hint))
    return false;

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentTeletext.player);
  if(player == nullptr)
    return false;

  if(m_CurrentTeletext.id < 0 ||
     m_CurrentTeletext.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

bool CVideoPlayer::OpenRadioRDSStream(CDVDStreamInfo& hint)
{
  if (!m_VideoPlayerRadioRDS->CheckStream(hint))
    return false;

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentRadioRDS.player);
  if(player == nullptr)
    return false;

  if(m_CurrentRadioRDS.id < 0 ||
     m_CurrentRadioRDS.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

bool CVideoPlayer::OpenAudioID3Stream(CDVDStreamInfo& hint)
{
  if (!m_VideoPlayerAudioID3->CheckStream(hint))
    return false;

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentAudioID3.player);
  if (player == nullptr)
    return false;

  if (m_CurrentAudioID3.id < 0 || m_CurrentAudioID3.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

bool CVideoPlayer::CloseStream(CCurrentStream& current, bool bWaitForBuffers)
{
  if (current.id < 0)
    return false;

  CLog::Log(LOGINFO, "Closing stream player {}", current.player);

  if(bWaitForBuffers)
    SetCaching(CACHESTATE_DONE);

  //! @todo: CloseStream() primarily closes a stream player. SetEnableStream()
  //! call below should be moved away from this method to the places where
  //! stream enable/disable is actually intended, avoiding stale stream
  //! identification from reaching the demuxer.
  SetEnableStream(current, false);

  IDVDStreamPlayer* player = GetStreamPlayer(current.player);
  if (player)
  {
    if ((current.type == StreamType::AUDIO && current.syncState != IDVDStreamPlayer::SYNC_INSYNC) ||
        (current.type == StreamType::VIDEO && current.syncState != IDVDStreamPlayer::SYNC_INSYNC) ||
        m_bAbortRequest)
      bWaitForBuffers = false;
    player->CloseStream(bWaitForBuffers);
  }

  current.Clear();
  return true;
}

void CVideoPlayer::SeekBuffers(const double pts, const bool accurate, const bool sync)
{
  FlushBuffers(pts, accurate, sync, pts == DVD_NOPTS_VALUE ? std::nullopt : std::optional{pts});
}

bool CVideoPlayer::SeekDemuxer(const double time, const bool backwards, double* startpts)
{
  return m_pDemuxer && m_pDemuxer->SeekTime(time, backwards, startpts);
}

void CVideoPlayer::FlushStreamPlayers(const bool sync, std::optional<double>)
{
  m_VideoPlayerAudio->Flush(sync);
  m_VideoPlayerVideo->Flush(sync);
}

void CVideoPlayer::CloseStreamPlayers(const bool waitForBuffers)
{
  CloseStream(m_CurrentAudio, waitForBuffers);
  CloseStream(m_CurrentVideo, waitForBuffers);
}

void CVideoPlayer::FlushBuffers(const double pts,
                                const bool accurate,
                                const bool sync,
                                const std::optional<double> seekPts)
{
  m_syncStartPtsWait.reset();
  m_syncWait.reset();
  CLog::Log(LOGDEBUG, "CVideoPlayer::FlushBuffers - flushing buffers");

  double startpts;
  if (accurate)
    startpts = pts;
  else
    startpts = DVD_NOPTS_VALUE;

  m_SpeedState.Reset(pts);

  if (sync)
  {
    m_CurrentAudio.inited = false;
    m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_FORCE;
    m_CurrentAudio.starttime = DVD_NOPTS_VALUE;
    m_CurrentVideo.inited = false;
    m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_FORCE;
    m_CurrentVideo.starttime = DVD_NOPTS_VALUE;
    m_CurrentVideo.starttimePending = false;
    m_CurrentSubtitle.inited = false;
    m_CurrentTeletext.inited = false;
    m_CurrentRadioRDS.inited  = false;
  }

  m_CurrentAudio.dts         = DVD_NOPTS_VALUE;
  m_CurrentAudio.replaying = false;
  m_CurrentAudio.startpts    = startpts;
  m_CurrentAudio.packets = 0;

  m_CurrentVideo.dts         = DVD_NOPTS_VALUE;
  m_CurrentVideo.replaying = false;
  m_CurrentVideo.startpts    = startpts;
  m_CurrentVideo.packets = 0;

  m_CurrentSubtitle.dts      = DVD_NOPTS_VALUE;
  m_CurrentSubtitle.startpts = startpts;
  m_CurrentSubtitle.packets = 0;

  m_CurrentTeletext.dts      = DVD_NOPTS_VALUE;
  m_CurrentTeletext.startpts = startpts;
  m_CurrentTeletext.packets = 0;

  m_CurrentRadioRDS.dts      = DVD_NOPTS_VALUE;
  m_CurrentRadioRDS.startpts = startpts;
  m_CurrentRadioRDS.packets = 0;

  m_CurrentAudioID3.dts = DVD_NOPTS_VALUE;
  m_CurrentAudioID3.startpts = startpts;
  m_CurrentAudioID3.packets = 0;

  FlushStreamPlayers(sync, seekPts);
  m_VideoPlayerSubtitle->Flush();
  m_VideoPlayerTeletext->Flush();
  m_VideoPlayerRadioRDS->Flush();
  m_VideoPlayerAudioID3->Flush();

  // drop queued pre-seek frames to avoid starving RenderManager's buffer pool so post-seek overlays/subtitles do not get dropped
  if (sync)
    m_renderManager.DiscardBuffer();

  if (m_playSpeed == DVD_PLAYSPEED_NORMAL || m_playSpeed == DVD_PLAYSPEED_PAUSE ||
      m_processInfo->IsTempoAllowed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL))
  {
    // make sure players are properly flushed, should put them in stalled state
    auto msg = std::make_shared<CDVDMsgGeneralSynchronize>(1s, SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO);
    m_VideoPlayerAudio->SendMessage(msg, 1);
    m_VideoPlayerVideo->SendMessage(msg, 1);
    msg->Wait(m_bStop, 0);

    // purge any pending PLAYER_STARTED messages
    m_messenger.Flush(CDVDMsg::PLAYER_STARTED);

    // we should now wait for init cache
    SetCaching(CACHESTATE_FLUSH);
    if (sync)
    {
      m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_STARTING;
      m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_STARTING;
    }
  }

  if(pts != DVD_NOPTS_VALUE && sync)
    m_clock.Discontinuity(pts);
  UpdatePlayState(0);

  m_demuxerSpeed = DVD_PLAYSPEED_NORMAL;
  if (m_pDemuxer)
    m_pDemuxer->SetSpeed(DVD_PLAYSPEED_NORMAL);
}

// since we call ffmpeg functions to decode, this is being called in the same thread as ::Process() is
int CVideoPlayer::OnDiscNavResult(void* pData, int iMessage)
{
  if (!m_pInputStream)
    return 0;

#if defined(HAVE_LIBBLURAY)
  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
  {
    switch (iMessage)
    {
    case BD_EVENT_MENU_OVERLAY:
      m_overlayContainer.ProcessAndAddOverlayIfValid(
          *static_cast<std::shared_ptr<CDVDOverlay>*>(pData));
      break;
    case BD_EVENT_MENU:
      // Interactive menu visible?
      if (*static_cast<uint32_t*>(pData) == false)
      {
        m_dvd.state = DVDSTATE_NORMAL;
        m_dvd.iDVDStillTime = 0ms;
        CLog::Log(LOGDEBUG, "BD_EVENT_MENU - libbluray leave menu (DVDSTATE_NORMAL)");
      }
      else
      {
        // The disc may open a menu itself, so close the player controls as ShowVideoMenu does
        CServiceBroker::GetAnnouncementManager()->Announce(
            ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::Menu{}});
      }
      break;
    case BD_EVENT_PLAYLIST_STOP:
      m_dvd.state = DVDSTATE_NORMAL;
      m_dvd.iDVDStillTime = 0ms;
      // while the demuxer is being opened no streams are open yet, and a queued flush would only
      // discard the first packets of the streams opened next. The subtitle player isn't closed
      // on a stream change, so its overlays are flushed now.
      if (m_CurrentAudio.id >= 0 || m_CurrentVideo.id >= 0)
        m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_FLUSH));
      else
        m_VideoPlayerSubtitle->Flush();
      break;
    case BD_EVENT_SEEK:
      // Called from within a demuxer read, so only the players are flushed here. A queued
      // GENERAL_FLUSH would be handled only after the old streams have played out. Old
      // subtitles are cleared when the subtitle stream is reopened after the jump.
      m_VideoPlayerAudio->Flush(false);
      m_VideoPlayerVideo->Flush(false);
      m_dvd.seekFlushed = true;
      break;
    case BD_EVENT_AUDIO_STREAM:
      m_dvd.iSelectedAudioStream = *static_cast<int*>(pData);
      break;

    case BD_EVENT_PG_TEXTST_STREAM:
      m_dvd.iSelectedSPUStream = *static_cast<int*>(pData);
      break;
    case BD_EVENT_PG_TEXTST:
    {
      bool enable = (*static_cast<int*>(pData) != 0);
      m_VideoPlayerVideo->EnableSubtitle(enable);
      // Kept with the menu's stream choices (see UpdateContentState), so that the disc played
      // without its menu shows what the menu chose
      if (std::static_pointer_cast<CDVDInputStreamBluray>(m_pInputStream)->GetSupportedMenuType() ==
          MenuType::NATIVE)
        m_processInfo->GetVideoSettingsLocked().SetSubtitleVisible(enable);
    }
    break;
    case BD_EVENT_STILL_TIME:
    {
      if (m_dvd.state != DVDSTATE_STILL)
      {
        // else notify the player we have received a still frame

        m_dvd.iDVDStillTime = std::chrono::milliseconds(*static_cast<int*>(pData));
        m_dvd.iDVDStillStartTime = std::chrono::steady_clock::now();

        if (m_dvd.iDVDStillTime > 0ms)
          m_dvd.iDVDStillTime *= 1000;

        /* adjust for the output delay in the video queue */
        std::chrono::milliseconds time = 0ms;
        if (m_CurrentVideo.stream && m_dvd.iDVDStillTime > 0ms)
        {
          time = std::chrono::milliseconds(
              static_cast<int>(m_VideoPlayerVideo->GetOutputDelay() / (DVD_TIME_BASE / 1000)));
          if (time < 10000ms && time > 0ms)
            m_dvd.iDVDStillTime += time;
        }
        m_dvd.state = DVDSTATE_STILL;
        CLog::Log(LOGDEBUG, "BD_EVENT_STILL_TIME - waiting {} msec, with delay of {} msec",
                  m_dvd.iDVDStillTime.count(), time.count());
      }
    }
    break;
    case BD_EVENT_STILL:
    {
      bool on = static_cast<bool>(*static_cast<int*>(pData));
      if (on && m_dvd.state != DVDSTATE_STILL)
      {
        m_dvd.state = DVDSTATE_STILL;
        m_dvd.iDVDStillStartTime = std::chrono::steady_clock::now();
        m_dvd.iDVDStillTime = 0ms;
        CLog::Log(LOGDEBUG, "CDVDPlayer::OnDVDNavResult - libbluray DVDSTATE_STILL start");
      }
      else if (!on && m_dvd.state == DVDSTATE_STILL)
      {
        m_dvd.state = DVDSTATE_NORMAL;
        m_dvd.iDVDStillStartTime = {};
        m_dvd.iDVDStillTime = 0ms;
        CLog::Log(LOGDEBUG, "CDVDPlayer::OnDVDNavResult - libbluray DVDSTATE_STILL end");
      }
    }
    break;
    case BD_EVENT_MENU_ERROR:
    {
      m_dvd.state = DVDSTATE_NORMAL;
      CLog::Log(LOGDEBUG, "CVideoPlayer::OnDiscNavResult - libbluray menu not supported (DVDSTATE_NORMAL)");
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::BlurayMenuError{}});
    }
    break;
    case BD_EVENT_ENC_ERROR:
    {
      m_dvd.state = DVDSTATE_NORMAL;
      CLog::Log(LOGDEBUG, "CVideoPlayer::OnDiscNavResult - libbluray the disc/file is encrypted and can't be played (DVDSTATE_NORMAL)");
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::BlurayEncryptedError{}});
    }
    break;
    case BD_EVENT_DISCONTINUITY:
      CLog::Log(LOGDEBUG,
                "CVideoPlayer::OnDiscNavResult - libbluray discontinuity detected (DEMUXER_RESET)");
      m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::DEMUXER_RESET));
      break;
    default:
      break;
    }

    return 0;
  }
#endif

  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);

    switch (iMessage)
    {
    case DVDNAV_STILL_FRAME:
      {
        dvdnav_still_event_t *still_event = static_cast<dvdnav_still_event_t*>(pData);
        // should wait the specified time here while we let the player running
        // after that call dvdnav_still_skip(m_dvdnav);

        if (m_dvd.state != DVDSTATE_STILL)
        {
          // else notify the player we have received a still frame

          if(still_event->length < 0xff)
            m_dvd.iDVDStillTime = std::chrono::seconds(still_event->length);
          else
            m_dvd.iDVDStillTime = 0ms;

          m_dvd.iDVDStillStartTime = std::chrono::steady_clock::now();

          /* adjust for the output delay in the video queue */
          std::chrono::milliseconds time = 0ms;
          if (m_CurrentVideo.stream && m_dvd.iDVDStillTime > 0ms)
          {
            time = std::chrono::milliseconds(
                static_cast<int>(m_VideoPlayerVideo->GetOutputDelay() / (DVD_TIME_BASE / 1000)));
            if (time < 10000ms && time > 0ms)
              m_dvd.iDVDStillTime += time;
          }
          m_dvd.state = DVDSTATE_STILL;
          CLog::Log(LOGDEBUG, "DVDNAV_STILL_FRAME - waiting {} sec, with delay of {} msec",
                    still_event->length, time.count());
        }
        return NAVRESULT_HOLD;
      }
      break;
    case DVDNAV_SPU_CLUT_CHANGE:
      {
        m_VideoPlayerSubtitle->SendMessage(
            std::make_shared<CDVDMsgSubtitleClutChange>((uint8_t*)pData));
      }
      break;
    case DVDNAV_SPU_STREAM_CHANGE:
      {
        dvdnav_spu_stream_change_event_t* event = static_cast<dvdnav_spu_stream_change_event_t*>(pData);

        int iStream = event->physical_wide;
        bool visible = !(iStream & 0x80);

        SetSubtitleVisibleInternal(visible);

        if (iStream >= 0)
          m_dvd.iSelectedSPUStream = (iStream & ~0x80);
        else
          m_dvd.iSelectedSPUStream = -1;

        m_CurrentSubtitle.stream = NULL;
      }
      break;
    case DVDNAV_AUDIO_STREAM_CHANGE:
      {
        dvdnav_audio_stream_change_event_t* event = static_cast<dvdnav_audio_stream_change_event_t*>(pData);
        // Tell system what audiostream should be opened by default
        m_dvd.iSelectedAudioStream = event->physical;
        m_CurrentAudio.stream = NULL;
      }
      break;
    case DVDNAV_HIGHLIGHT:
      {
        int iButton = pStream->GetCurrentButton();
        CLog::Log(LOGDEBUG, "DVDNAV_HIGHLIGHT: Highlight button {}", iButton);
        m_VideoPlayerSubtitle->UpdateOverlayInfo(std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream), LIBDVDNAV_BUTTON_NORMAL);
      }
      break;
    case DVDNAV_VTS_CHANGE:
      {
        CLog::Log(LOGDEBUG, "DVDNAV_VTS_CHANGE");

        //Make sure we clear all the old overlays here, or else old forced items are left.
        m_overlayContainer.Clear();

        //Force an aspect ratio that is set in the dvdheaders if available
        m_CurrentVideo.hint.aspect = static_cast<double>(pStream->GetVideoAspectRatio());
        if( m_VideoPlayerVideo->IsInited() )
          m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgDouble>(
              CDVDMsg::VIDEO_SET_ASPECT, m_CurrentVideo.hint.aspect));

        m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NAV);
        m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
        UpdateContent();

        return NAVRESULT_HOLD;
      }
      break;
    case DVDNAV_CELL_CHANGE:
      {
        CLog::Log(LOGDEBUG, "DVDNAV_CELL_CHANGE");

        if (m_dvd.state != DVDSTATE_STILL)
          m_dvd.state = DVDSTATE_NORMAL;

        // A title can change without the demuxer being reopened, so record it here too
        SaveInputStreamState();
      }
      break;
    case DVDNAV_NAV_PACKET:
      {
          // this should be possible to use to make sure we get
          // seamless transitions over these boundaries
          // if we remember the old vobunits boundaries
          // when a packet comes out of demuxer that has
          // pts values outside that boundary, it belongs
          // to the new vobunit, which has new timestamps
          UpdatePlayState(0);
      }
      break;
    case DVDNAV_HOP_CHANNEL:
      {
        // This event is issued whenever a non-seamless operation has been executed.
        // Applications with fifos should drop the fifos content to speed up responsiveness.
        CLog::Log(LOGDEBUG, "DVDNAV_HOP_CHANNEL");
        if(m_dvd.state == DVDSTATE_SEEK)
          m_dvd.state = DVDSTATE_NORMAL;
        else
        {
          bool sync = !IsInMenuInternal();
          FlushBuffers(DVD_NOPTS_VALUE, false, sync);
          m_dvd.syncClock = true;
          m_dvd.state = DVDSTATE_NORMAL;
          if (m_pDemuxer)
            m_pDemuxer->Flush();
        }

        return NAVRESULT_ERROR;
      }
      break;
    case DVDNAV_STOP:
      {
        CLog::Log(LOGDEBUG, "DVDNAV_STOP");
        m_dvd.state = DVDSTATE_NORMAL;
      }
      break;
    case DVDNAV_ERROR:
      {
        CLog::Log(LOGDEBUG, "DVDNAV_ERROR");
        m_dvd.state = DVDSTATE_NORMAL;
        CServiceBroker::GetAnnouncementManager()->Announce(
            ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::PlaybackFailed{}});
      }
      break;
    default:
    {}
      break;
    }
  }
  return NAVRESULT_NOP;
}

void CVideoPlayer::GetVideoResolution(unsigned int &width, unsigned int &height)
{
  RESOLUTION_INFO res = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  width = res.iWidth;
  height = res.iHeight;
}

bool CVideoPlayer::OnAction(const CAction &action)
{
#define THREAD_ACTION(action) \
  do \
  { \
    if (!IsCurrentThread()) \
    { \
      m_messenger.Put( \
          std::make_shared<CDVDMsgType<CAction>>(CDVDMsg::GENERAL_GUI_ACTION, action)); \
      return true; \
    } \
  } while (false)

  std::shared_ptr<CDVDInputStream::IMenus> pMenus = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);
  if (pMenus)
  {
    if (m_dvd.state == DVDSTATE_STILL && m_dvd.iDVDStillTime != 0ms &&
        pMenus->GetTotalButtons() == 0)
    {
      switch(action.GetID())
      {
        case ACTION_NEXT_ITEM:
        case ACTION_MOVE_RIGHT:
        case ACTION_MOVE_UP:
        case ACTION_SELECT_ITEM:
          {
            THREAD_ACTION(action);
            /* this will force us out of the stillframe */
            CLog::Log(LOGDEBUG, "{} - User asked to exit stillframe", __FUNCTION__);
            m_dvd.iDVDStillStartTime = {};
            m_dvd.iDVDStillTime = 1ms;
          }
          return true;
      }
    }


    switch (action.GetID())
    {
    case ACTION_SHOW_VIDEOMENU:   // start button
      {
        THREAD_ACTION(action);
        CLog::LogF(LOGDEBUG, "Trying to go to the menu");
        if (pMenus->OnMenu())
        {
          if (m_playSpeed == DVD_PLAYSPEED_PAUSE)
          {
            SetPlaySpeed(DVD_PLAYSPEED_NORMAL);
            m_callback.OnPlayBackResumed();
          }

          // Let everyone know that we've gone to the menu
          CServiceBroker::GetAnnouncementManager()->Announce(
              ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::Menu{}});
        }
        return true;
      }
      break;
    }

    if (pMenus->IsInMenu())
    {
      switch (action.GetID())
      {
      case ACTION_NEXT_ITEM:
        THREAD_ACTION(action);
        CLog::Log(LOGDEBUG, " - pushed next in menu, stream will decide");
        if (pMenus->CanSeek() && GetChapterCount() > 0 && GetChapter() < GetChapterCount())
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(GetChapter() + 1));
        else
          pMenus->OnNext();

        m_processInfo->SeekFinished(0);
        return true;
      case ACTION_PREV_ITEM:
        THREAD_ACTION(action);
        CLog::Log(LOGDEBUG, " - pushed prev in menu, stream will decide");
        if (pMenus->CanSeek() && GetChapterCount() > 0 && GetChapter() > 0)
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(GetPreviousChapter()));
        else
          pMenus->OnPrevious();

        m_processInfo->SeekFinished(0);
        return true;
      case ACTION_PREVIOUS_MENU:
      case ACTION_NAV_BACK:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - menu back");
          pMenus->OnBack();
        }
        break;
      case ACTION_MOVE_LEFT:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move left");
          pMenus->OnLeft();
        }
        break;
      case ACTION_MOVE_RIGHT:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move right");
          pMenus->OnRight();
        }
        break;
      case ACTION_MOVE_UP:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move up");
          pMenus->OnUp();
        }
        break;
      case ACTION_MOVE_DOWN:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move down");
          pMenus->OnDown();
        }
        break;

      case ACTION_MOUSE_MOVE:
      case ACTION_MOUSE_LEFT_CLICK:
        {
          CRect rs, rd, rv;
          m_renderManager.GetVideoRect(rs, rd, rv);
          CPoint pt(action.GetAmount(), action.GetAmount(1));
          if (!rd.PtInRect(pt))
            return false; // out of bounds
          THREAD_ACTION(action);
          // convert to video coords...
          pt -= CPoint(rd.x1, rd.y1);
          pt.x *= rs.Width() / rd.Width();
          pt.y *= rs.Height() / rd.Height();
          pt += CPoint(rs.x1, rs.y1);
          if (action.GetID() == ACTION_MOUSE_LEFT_CLICK)
          {
            if (pMenus->OnMouseClick(pt))
              return true;
            else
            {
              CServiceBroker::GetAppMessenger()->PostMsg(
                  TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                  static_cast<void*>(new CAction(ACTION_TRIGGER_OSD)));
              return false;
            }
          }
          return pMenus->OnMouseMove(pt);
        }
        break;
      case ACTION_SELECT_ITEM:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - button select");
          // show button pushed overlay
          if(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
            m_VideoPlayerSubtitle->UpdateOverlayInfo(std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream), LIBDVDNAV_BUTTON_CLICKED);

          pMenus->ActivateButton();
        }
        break;
      case REMOTE_0:
      case REMOTE_1:
      case REMOTE_2:
      case REMOTE_3:
      case REMOTE_4:
      case REMOTE_5:
      case REMOTE_6:
      case REMOTE_7:
      case REMOTE_8:
      case REMOTE_9:
        {
          THREAD_ACTION(action);
          // Offset from key codes back to button number
          int button = action.GetID() - REMOTE_0;
          CLog::Log(LOGDEBUG, " - button pressed {}", button);
          pMenus->SelectButton(button);
        }
       break;
      default:
        return false;
        break;
      }
      return true; // message is handled
    }
  }

  pMenus.reset();

  switch (action.GetID())
  {
    case ACTION_NEXT_ITEM:
      if (GetChapter() > 0 && GetChapter() < GetChapterCount())
      {
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(GetChapter() + 1));
        m_processInfo->SeekFinished(0);
        return true;
      }
      else if (SeekScene(Direction::FORWARD))
        return true;
      else
        break;
    case ACTION_PREV_ITEM:
      if (GetChapter() > 0)
      {
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(GetPreviousChapter()));
        m_processInfo->SeekFinished(0);
        return true;
      }
      else if (SeekScene(Direction::BACKWARD))
        return true;
      else
        break;
    case ACTION_TOGGLE_COMMSKIP:
      m_SkipCommercials = !m_SkipCommercials;
      CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::PlayerEvent{
          ANNOUNCEMENT::EVENT::PLAYER::ToggleSkipCommercials{m_SkipCommercials}});
      break;

    case ACTION_PLAYER_DEBUG:
      m_renderManager.ToggleDebug();
      break;
    case ACTION_PLAYER_DEBUG_VIDEO:
      m_renderManager.ToggleDebugVideo();
      break;

    case ACTION_PLAYER_PROCESS_INFO:
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::ProcessInfo{}});
      return true;
  }

  // return false to inform the caller we didn't handle the message
  return false;
}

bool CVideoPlayer::IsInMenuInternal() const
{
  auto* pStream = m_pInputStream ? m_pInputStream->GetIMenus() : nullptr;
  if (pStream)
  {
    if (m_dvd.state == DVDSTATE_STILL)
      return true;
    else
      return pStream->IsInMenu();
  }
  return false;
}


bool CVideoPlayer::IsInMenu() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.isInMenu;
}

MenuType CVideoPlayer::GetSupportedMenuType() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.menuType;
}

std::string CVideoPlayer::GetPlayerState()
{
  std::unique_lock lock(m_StateSection);
  return m_State.player_state;
}

bool CVideoPlayer::SetPlayerState(const std::string& state)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetState>(state));
  return true;
}

int CVideoPlayer::GetChapterCount() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.chapters.size();
}

int CVideoPlayer::GetChapter() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.chapter;
}

void CVideoPlayer::GetChapterName(std::string& strChapterName, int chapterIdx) const
{
  std::unique_lock lock(m_StateSection);
  if (chapterIdx == -1 && m_State.chapter > 0 && m_State.chapter <= (int) m_State.chapters.size())
    strChapterName = m_State.chapters[m_State.chapter - 1].first;
  else if (chapterIdx > 0 && chapterIdx <= (int) m_State.chapters.size())
    strChapterName = m_State.chapters[chapterIdx - 1].first;
}

int CVideoPlayer::SeekChapter(int iChapter)
{
  if (GetChapter() > 0)
  {
    if (iChapter < 0)
      iChapter = 0;
    if (iChapter > GetChapterCount())
      return 0;

    // Seek to the chapter.
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(iChapter));
    SynchronizeDemuxer();
  }

  return 0;
}

int64_t CVideoPlayer::GetChapterPos(int chapterIdx) const
{
  std::unique_lock lock(m_StateSection);
  if (chapterIdx > 0 && chapterIdx <= static_cast<int>(m_State.chapters.size()))
    return std::chrono::round<std::chrono::seconds>(m_State.chapters[chapterIdx - 1].second)
        .count();

  return -1;
}

std::optional<std::chrono::milliseconds> CVideoPlayer::GetChapterPosMs(int chapterIdx) const
{
  std::unique_lock lock(m_StateSection);
  if (chapterIdx > 0 && chapterIdx <= static_cast<int>(m_State.chapters.size()))
    return m_State.chapters[chapterIdx - 1].second;

  return std::nullopt;
}

int CVideoPlayer::ToRawChapter(int visibleChapter) const
{
  std::unique_lock lock(m_StateSection);
  if (visibleChapter > 0 && visibleChapter <= static_cast<int>(m_State.rawChapters.size()))
    return m_State.rawChapters[visibleChapter - 1];

  return visibleChapter;
}

int CVideoPlayer::GetPreviousChapter()
{
  // 5-second grace period from chapter start to skip backwards to previous chapter
  // Afterwards skip to start of current chapter.
  const int chapter = GetChapter();

  if (chapter > 0 && (GetTime() < (GetChapterPos(chapter) + 5) * 1000))
    return chapter - 1;
  else
    return chapter;
}

bool CVideoPlayer::HasBookmarks() const
{
  std::unique_lock lock(m_StateSection);
  return !m_State.m_bookmarks.empty();
}

std::vector<std::chrono::milliseconds> CVideoPlayer::GetBookmarks() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.m_bookmarks;
}

void CVideoPlayer::SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
{
  std::unique_lock lock(m_StateSection);
  m_State.m_bookmarks = bookmarks;
  CServiceBroker::GetDataCacheCore().SetBookmarks(bookmarks);
}

int CVideoPlayer::GetPreviousBookmark(std::chrono::milliseconds ts)
{
  std::unique_lock lock(m_StateSection);
  std::vector<std::chrono::milliseconds> bookmarks = m_State.m_bookmarks;

  if (bookmarks.empty())
    return -1;

  // Add grace period of 5 seconds to make it easier to skip backwards through bookmarks
  //! @todo reduce to 2 seconds if seek accuracy can be improved
  const std::chrono::milliseconds adjusted_ts = ts - 5s;

  size_t idx{0};
  while (idx < bookmarks.size() && bookmarks[idx] < adjusted_ts)
    ++idx;

  return idx > 0 ? static_cast<int>(idx) - 1 : -1;
}

int CVideoPlayer::GetNextBookmark(std::chrono::milliseconds ts)
{
  std::unique_lock lock(m_StateSection);
  std::vector<std::chrono::milliseconds> bookmarks = m_State.m_bookmarks;

  if (bookmarks.empty())
    return -1;

  size_t idx{0};
  while (idx < bookmarks.size() && bookmarks[idx] <= ts)
    ++idx;

  return idx < bookmarks.size() ? idx : -1;
}

std::optional<std::chrono::milliseconds> CVideoPlayer::GetBookmarkPos(int idx)
{
  std::unique_lock lock(m_StateSection);
  if (idx >= 0 && static_cast<size_t>(idx) < m_State.m_bookmarks.size())
    return m_State.m_bookmarks[idx];
  else
    return std::nullopt;
}

void CVideoPlayer::AddSubtitle(const std::string& strSubPath)
{
  m_messenger.Put(
      std::make_shared<CDVDMsgType<std::string>>(CDVDMsg::SUBTITLE_ADDFILE, strSubPath));
}

bool CVideoPlayer::IsCaching() const
{
  std::unique_lock lock(m_StateSection);
  return !m_State.isInMenu && m_State.caching;
}

int CVideoPlayer::GetCacheLevel() const
{
  std::unique_lock lock(m_StateSection);
  return (int)(m_State.cache_level * 100);
}

bool CVideoPlayer::IsWaitingForAudio() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.waitingForAudio;
}

int CVideoPlayer::GetWaitingForAudioRemaining() const
{
  std::unique_lock lock(m_StateSection);
  return static_cast<int>(std::lround(m_State.waitingForAudioRemaining * 100));
}

double CVideoPlayer::GetQueueTime()
{
  int a = m_VideoPlayerAudio->GetLevel();
  int v = m_processInfo->GetLevelVQ();
  return std::max(a, v) * m_messageQueueTimeSize * 1000.0 / 100.0;
}

int CVideoPlayer::AddSubtitleFile(const std::string& filename, const std::string& subfilename)
{
  std::string ext = URIUtils::GetExtension(filename);
  std::string vobsubfile = subfilename;
  if (ext == ".idx" || ext == ".sup")
  {
    std::shared_ptr<CDVDDemux> pDemux;
    if (ext == ".idx")
    {
      if (vobsubfile.empty())
      {
        // find corresponding .sub (e.g. in case of manually selected .idx sub)
        vobsubfile = CUtil::GetVobSubSubFromIdx(filename);
        if (vobsubfile.empty())
          return -1;
      }

      auto pDemuxVobsub = std::make_shared<CDVDDemuxVobsub>();
      if (!pDemuxVobsub->Open(filename, STREAM_SOURCE_NONE, vobsubfile))
        return -1;

      m_SelectionStreams.Update(nullptr, pDemuxVobsub.get(), vobsubfile);
      pDemux = pDemuxVobsub;
    }
    else // .sup file
    {
      CFileItem item(filename, false);
      std::shared_ptr<CDVDInputStream> pInput;
      pInput = CDVDFactoryInputStream::CreateInputStream(nullptr, item);
      if (!pInput || !pInput->Open())
        return -1;

      auto pDemuxFFmpeg = std::make_shared<CDVDDemuxFFmpeg>();
      if (!pDemuxFFmpeg->Open(pInput, false))
        return -1;

      m_SelectionStreams.Update(nullptr, pDemuxFFmpeg.get(), filename);
      pDemux = pDemuxFFmpeg;
    }

    ExternalStreamInfo info = CUtil::GetExternalStreamDetailsFromFilename(
        m_item.GetDynPath(), filename,
        m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag() : nullptr);

    for (auto sub : pDemux->GetStreams())
    {
      if (sub->type != StreamType::SUBTITLE)
        continue;

      int index = m_SelectionStreams.TypeIndexOf(
          StreamType::SUBTITLE, m_SelectionStreams.Source(STREAM_SOURCE_DEMUX_SUB, filename),
          sub->demuxerId, sub->uniqueId);
      SelectionStream& stream = m_SelectionStreams.Get(StreamType::SUBTITLE, index);

      if (stream.name.empty())
        stream.name = info.name;

      if (stream.language.IsUndetermined() && info.language.IsValid())
        stream.language = info.language;

      if (static_cast<StreamFlags>(info.flag) != StreamFlags::FLAG_NONE)
        stream.flags = static_cast<StreamFlags>(info.flag);
    }

    UpdateContent();
    // the demuxer id is unique
    m_subtitleDemuxerMap[pDemux->GetDemuxerId()] = pDemux;
    return m_SelectionStreams.TypeIndexOf(
        StreamType::SUBTITLE, m_SelectionStreams.Source(STREAM_SOURCE_DEMUX_SUB, filename),
        pDemux->GetDemuxerId(), 0);
  }

  if(ext == ".sub")
  {
    // if this looks like vobsub file (i.e. .idx found), add it as such
    std::string vobsubidx = CUtil::GetVobSubIdxFromSub(filename);
    if (!vobsubidx.empty())
      return AddSubtitleFile(vobsubidx, filename);
  }

  SelectionStream s;
  s.source   = m_SelectionStreams.Source(STREAM_SOURCE_TEXT, filename);
  s.type = StreamType::SUBTITLE;
  s.id       = 0;
  s.filename = filename;
  ExternalStreamInfo info = CUtil::GetExternalStreamDetailsFromFilename(
      m_item.GetDynPath(), filename, m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag() : nullptr);
  s.name = info.name;
  s.language = info.language;
  if (static_cast<StreamFlags>(info.flag) != StreamFlags::FLAG_NONE)
    s.flags = static_cast<StreamFlags>(info.flag);

  m_SelectionStreams.Update(s);
  UpdateContent();
  return m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, s.source, s.demuxerId, s.id);
}

namespace
{
int CalculateCurrentChapter(
    std::chrono::milliseconds currentTime,
    const std::vector<std::pair<std::string, std::chrono::milliseconds>>& chapters)
{
  // Chapters are assumed to be sorted in increasing timestamp order
  if (chapters.empty() || currentTime < chapters[0].second)
    return 0;

  const std::size_t end = chapters.size() - 1;

  for (std::size_t i = 0; i < end; ++i)
  {
    if (currentTime >= chapters[i].second && currentTime < chapters[i + 1].second)
      return i + 1;
  }
  if (currentTime >= chapters[end].second)
    return static_cast<int>(end + 1);

  return 0;
}

// A chapter is fully cut (i.e. not reachable/visible to the user) if its whole
// [start, end) span, on the original (pre-EDL) timeline, is covered by the union of one or
// more contiguous/overlapping EDL CUTs.
bool IsChapterFullyCut(const CEdl& edl,
                       std::chrono::milliseconds chapterStart,
                       std::chrono::milliseconds chapterEnd)
{
  if (!edl.HasCuts())
    return false;

  // GetRawEditList() is sorted ascending by start
  std::chrono::milliseconds covered{chapterStart};
  for (const EDL::Edit& edit : edl.GetRawEditList())
  {
    if (edit.action != EDL::Action::CUT || edit.end <= covered)
      continue;
    if (edit.start > covered)
      break; // gap between cuts - some visible content remains

    covered = edit.end;
    if (covered >= chapterEnd)
      return true;
  }
  return false;
}

// Translate a raw demuxer/inputstream chapter number to the corresponding 1-based visible
// chapter number using a just-built rawChapters map. Returns 0 if rawChapter has no visible
// counterpart (e.g. it was filtered out as fully cut).
int ToVisibleChapter(const std::vector<int>& rawChapters, int rawChapter)
{
  const auto it = std::ranges::find(rawChapters, rawChapter);
  if (it != rawChapters.end())
    return static_cast<int>(std::distance(rawChapters.begin(), it)) + 1;

  return 0;
}
} // namespace

void CVideoPlayer::UpdatePlayState(double timeout)
{
  if (Platform())
    return;
  if (m_State.timestamp != 0 &&
      m_State.timestamp + DVD_MSEC_TO_TIME(timeout) > m_clock.GetAbsoluteClock())
    return;

  SPlayerState state(m_State);

  state.dts = DVD_NOPTS_VALUE;
  if (m_CurrentVideo.dts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentVideo.dts;
  else if (m_CurrentAudio.dts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentAudio.dts;
  else if (m_CurrentVideo.startpts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentVideo.startpts;
  else if (m_CurrentAudio.startpts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentAudio.startpts;

  state.startTime = 0;
  state.timeMin = 0;

  std::shared_ptr<CDVDInputStream::IMenus> pMenu = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);

  bool chapterNbEnabled{false};

  if (m_pDemuxer)
  {
    const std::chrono::milliseconds rawStreamLength{m_pDemuxer->GetStreamLength()};

    state.chapters.clear();
    state.rawChapters.clear();
    if (const int chapterCount = m_pDemuxer->GetChapterCount(); chapterCount > 0)
    {
      for (int i = 0, ie = chapterCount; i < ie; ++i)
      {
        const std::chrono::milliseconds rawStart{m_pDemuxer->GetChapterPos(i + 1)};
        // GetStreamLength() returns 0 when the duration is unknown (e.g. live/network
        // streams)
        const std::chrono::milliseconds rawEnd{
            i + 1 < ie ? m_pDemuxer->GetChapterPos(i + 2)
                       : (rawStreamLength > rawStart ? rawStreamLength
                                                     : std::chrono::milliseconds::max())};
        if (IsChapterFullyCut(m_Edl, rawStart, rawEnd))
          continue;

        auto& p = state.chapters.emplace_back(std::string{}, m_Edl.GetTimeWithoutCuts(rawStart));
        m_pDemuxer->GetChapterName(p.first, i + 1);
        state.rawChapters.emplace_back(i + 1);
      }
    }

    if (IsInMenuInternal() && pMenu && !pMenu->CanSeek())
    {
      state.chapter = 0;
    }
    else
    {
      state.chapter = ToVisibleChapter(state.rawChapters, m_pDemuxer->GetChapter());
      chapterNbEnabled = true;
    }

    state.time = DVD_TIME_TO_MSEC(GetCaughtUpClock());

    state.timeMax = static_cast<double>(rawStreamLength.count());
  }

  state.canpause = false;
  state.canseek = false;
  state.cantempo = false;
  state.isInMenu = false;
  state.menuType = MenuType::NONE;

  if (m_pInputStream)
  {
    CDVDInputStream::ITimes* pTimes = m_pInputStream->GetITimes();
    CDVDInputStream::IDisplayTime* pDisplayTime = m_pInputStream->GetIDisplayTime();

    CDVDInputStream::ITimes::Times times;
    const bool haveTimes = pTimes && pTimes->GetTimes(times);

    // Raw (pre-EDL) upper bound of the stream, needed below to tell whether the last
    // chapter is fully contained within a trailing EDL cut.
    std::chrono::milliseconds rawStreamEnd{std::chrono::milliseconds::max()};
    if (haveTimes)
      rawStreamEnd = std::chrono::milliseconds(DVD_TIME_TO_MSEC(times.ptsEnd - times.ptsStart));
    else if (pDisplayTime && pDisplayTime->GetTotalTime() > 0)
      rawStreamEnd = std::chrono::milliseconds(pDisplayTime->GetTotalTime());

    CDVDInputStream::IChapter* pChapter = m_pInputStream->GetIChapter();
    if (pChapter)
    {
      state.chapters.clear();
      state.rawChapters.clear();
      if (const int chapterCount = pChapter->GetChapterCount(); chapterCount > 0)
      {
        for (int i = 0, ie = chapterCount; i < ie; ++i)
        {
          const std::chrono::milliseconds rawStart{pChapter->GetChapterPos(i + 1)};
          const std::chrono::milliseconds rawEnd{i + 1 < ie ? pChapter->GetChapterPos(i + 2)
                                                            : rawStreamEnd};
          if (IsChapterFullyCut(m_Edl, rawStart, rawEnd))
            continue;

          auto& p = state.chapters.emplace_back(std::string{}, m_Edl.GetTimeWithoutCuts(rawStart));
          pChapter->GetChapterName(p.first, i + 1);
          state.rawChapters.emplace_back(i + 1);
        }
      }

      if (IsInMenuInternal() && pMenu && !pMenu->CanSeek())
      {
        state.chapter = 0;
      }
      else
      {
        state.chapter = ToVisibleChapter(state.rawChapters, pChapter->GetChapter());
        chapterNbEnabled = true;
      }
    }

    if (haveTimes)
    {
      state.startTime = times.startTime;
      state.time = (m_clock.GetClock() - times.ptsStart) * 1000 / DVD_TIME_BASE;
      state.timeMax = (times.ptsEnd - times.ptsStart) * 1000 / DVD_TIME_BASE;
      state.timeMin = (times.ptsBegin - times.ptsStart) * 1000 / DVD_TIME_BASE;
      state.time_offset = -times.ptsStart;
    }
    else if (pDisplayTime && pDisplayTime->GetTotalTime() > 0)
    {
      if (state.dts != DVD_NOPTS_VALUE)
      {
        int dispTime = 0;
        if (m_CurrentVideo.id >= 0 && m_CurrentVideo.dispTime)
          dispTime = m_CurrentVideo.dispTime;
        else if (m_CurrentAudio.dispTime)
          dispTime = m_CurrentAudio.dispTime;

        state.time_offset = DVD_MSEC_TO_TIME(dispTime) - state.dts;
      }
      state.time += state.time_offset * 1000 / DVD_TIME_BASE;
      state.timeMax = pDisplayTime->GetTotalTime();
    }
    else
    {
      state.time_offset = 0;
    }

    if (pMenu)
    {
      if (!pMenu->GetState(state.player_state))
        state.player_state = "";

      if (m_dvd.state == DVDSTATE_STILL)
      {
        const auto now = std::chrono::steady_clock::now();
        const auto duration =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - m_dvd.iDVDStillStartTime);
        state.time = duration.count();
        state.timeMax = m_dvd.iDVDStillTime.count();
        state.isInMenu = true;
      }
      else if (IsInMenuInternal())
      {
        state.time = pDisplayTime->GetTime();
        state.isInMenu = true;
        if (!pMenu->CanSeek())
          state.time_offset = 0;
      }
      state.menuType = pMenu->GetSupportedMenuType();
    }

    state.canpause = m_pInputStream->CanPause();

    bool realtime = m_pInputStream->IsRealtime();
    state.cantempo = CanTempo() && !realtime;

    // Before the realtime state, which the audio player acts on as soon as it sees it
    m_processInfo->SetRealtimeAudioPassthrough(m_pInputStream->AllowsRealtimeAudioPassthrough());
    m_processInfo->SetStateRealtime(realtime);
  }

  state.timeInFile = state.time;
  if (m_Edl.HasCuts())
  {
    state.time = static_cast<double>(
        m_Edl.GetTimeWithoutCuts(std::chrono::milliseconds(std::lround(state.time))).count());
    state.timeMax = state.timeMax - static_cast<double>(m_Edl.GetTotalCutTime().count());
  }

  // Attempt to calculate the current chapter from the currently known playing position
  // The current chapter provided by the demuxer/inputstream is ahead by a cache duration most of the time.
  if (chapterNbEnabled)
  {
    const std::chrono::milliseconds currentTime{llrint(state.time)};
    const int playPosChapter = CalculateCurrentChapter(currentTime, state.chapters);

    // Successfully calculated a current chapter from the play position?
    // Overwrite the current chapter reported by the demuxer/inputstream
    if (playPosChapter > 0)
      state.chapter = playPosChapter;
  }

  // Convert to second resolution used outside of VideoPlayer for chapter positions
  std::vector<std::pair<std::string, int64_t>> chapters;
  chapters.reserve(state.chapters.size());
  for (const auto& chapter : state.chapters)
  {
    chapters.emplace_back(chapter.first,
                          std::chrono::round<std::chrono::seconds>(chapter.second).count());
  }

  CServiceBroker::GetDataCacheCore().SetChapters(chapters);

  if (m_caching > CACHESTATE_DONE && m_caching < CACHESTATE_PLAY)
    state.caching = true;
  else
    state.caching = false;

  double queueTime = GetQueueTime();
  CacheInfo cache = GetCachingTimes();

  if (cache.valid)
  {
    state.cache_level = std::max(0.0, std::min(1.0, cache.level));
    state.cache_offset = cache.offset;
    state.cache_time = cache.time;
  }
  else
  {
    state.cache_level = std::min(1.0, queueTime / (m_messageQueueTimeSize * 1000.0));
    state.cache_offset = queueTime / state.timeMax;
    state.cache_time = queueTime / 1000.0;
  }

  state.waitingForAudio = IsPresentationSuspended(SuspendReason::AUDIO_FORMAT_CHANGE);
  state.waitingForAudioRemaining = 0.0;
  if (state.waitingForAudio)
  {
    const double total =
        static_cast<double>(m_audioFormatHoldTimer.GetInitialTimeoutValue().count());
    const double left = static_cast<double>(m_audioFormatHoldTimer.GetTimeLeft().count());
    state.waitingForAudioRemaining = total > 0.0 ? std::min(1.0, left / total) : 0.0;
  }

  XFILE::SCacheStatus status;
  if (m_pInputStream && m_pInputStream->GetCacheStatus(&status))
  {
    state.cache_bytes = status.forward;
    if(state.timeMax)
      state.cache_bytes += m_pInputStream->GetLength() * (int64_t)(queueTime / state.timeMax);
  }
  else
    state.cache_bytes = 0;

  state.timestamp = m_clock.GetAbsoluteClock();

  if (state.timeMax <= 0)
  {
    state.timeMax = state.time;
    state.timeMin = state.time;
  }
  if (state.timeMin == state.timeMax)
  {
    state.canseek = false;
    state.cantempo = false;
  }
  else
  {
    // A seek that fails moves the time all the same
    state.canseek = !m_pDemuxer || m_pDemuxer->CanSeek();
    state.canpause = true;
  }

  m_processInfo->SetPlayTimes(state.startTime, state.time, state.timeMin, state.timeMax);

  std::unique_lock lock(m_StateSection);
  m_State = state;
  m_stateClock = GetCaughtUpClock();
}

double CVideoPlayer::GetCaughtUpClock()
{
  // Let the clock catch up after seek
  const double clock{m_clock.GetClock()};
  if (m_CurrentVideo.startpts != DVD_NOPTS_VALUE && clock < m_CurrentVideo.startpts)
    return m_CurrentVideo.startpts;
  return clock;
}

bool CVideoPlayer::CanTempo()
{
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
}

int64_t CVideoPlayer::GetUpdatedTime()
{
  UpdatePlayState(0);
  return llrint(m_State.time);
}

void CVideoPlayer::SetDynamicRangeCompression(long drc)
{
  m_processInfo->GetVideoSettingsLocked().SetVolumeAmplification(static_cast<float>(drc) / 100);
  m_VideoPlayerAudio->SetDynamicRangeCompression(drc);
}

CVideoSettings CVideoPlayer::GetVideoSettings() const
{
  return m_processInfo->GetVideoSettings();
}

void CVideoPlayer::SetVideoSettings(CVideoSettings& settings)
{
  // The subtitle position is established by the overlay renderer and is not stored per file,
  // so settings loaded for a newly opened file must not overwrite it.
  CVideoSettings vs{settings};
  const CVideoSettings current{m_processInfo->GetVideoSettings()};
  vs.m_subtitleVerticalPosition = current.m_subtitleVerticalPosition;
  vs.m_subtitleVerticalPositionSave = current.m_subtitleVerticalPositionSave;

  m_processInfo->SetVideoSettings(vs);
  if (auto session = Platform())
  {
    session->SetSubTitleDelay(vs.m_SubtitleDelay);
    return;
  }
  m_renderManager.SetVideoSettings(vs);
  m_renderManager.SetDelay(static_cast<int>(vs.m_AudioDelay * 1000.0f));
  m_VideoPlayerVideo->EnableSubtitle(vs.m_SubtitleOn);
  m_VideoPlayerVideo->SetSubtitleDelay(static_cast<int>(-vs.m_SubtitleDelay * DVD_TIME_BASE));
}

void CVideoPlayer::FrameMove()
{
  m_renderManager.FrameMove();
}

void CVideoPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  if (auto session = Platform())
  {
    if (gui)
      session->RenderOverlays();
    return;
  }
  m_renderManager.Render(clear, 0, alpha, gui);
}

bool CVideoPlayer::CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  return m_renderManager.CompositeVideoCapture(result);
}

void CVideoPlayer::FlushRenderer()
{
  m_renderManager.Flush(true, true);
}

void CVideoPlayer::SetRenderViewMode(int mode, float par, float shift, bool stretch)
{
  m_processInfo->GetVideoSettingsLocked().SetViewMode(mode, par, shift, stretch);
  m_renderManager.SetVideoSettings(m_processInfo->GetVideoSettings());
  m_renderManager.SetViewMode(mode);
}

float CVideoPlayer::GetRenderAspectRatio() const
{
  return m_renderManager.GetAspectRatio();
}

void CVideoPlayer::GetRects(CRect& source, CRect& dest, CRect& view) const
{
  m_renderManager.GetVideoRect(source, dest, view);
}

unsigned int CVideoPlayer::GetOrientation() const
{
  return m_renderManager.GetOrientation();
}

void CVideoPlayer::TriggerUpdateResolution()
{
  std::string stereomode;
  m_renderManager.TriggerUpdateResolution(0, 0, 0, stereomode);
}

bool CVideoPlayer::IsRenderingVideo() const
{
  if (Platform())
    return IsPlaying();
  return m_renderManager.IsConfigured();
}

bool CVideoPlayer::HasVisibleOverlay() const
{
  return m_renderManager.HasVisibleOverlay();
}

bool CVideoPlayer::IsLiveStream() const
{
  if (!m_processInfo)
    return false;
  return m_processInfo->IsRealtimeStream();
}

bool CVideoPlayer::IsStreaming() const
{
  if (!m_processInfo)
    return false;
  return m_processInfo->IsStreaming();
}

bool CVideoPlayer::EvaluateIsStreaming() const
{
  if (m_pInputStream && m_pInputStream->IsStreaming())
    return true;

  if (m_pDemuxer && m_pDemuxer->IsStreaming())
    return true;

  if (!m_item.GetProperty(STREAM_PROPERTY_INPUTSTREAM).empty())
    return true;

  const std::string& mime = m_item.GetMimeType();
  if (StringUtils::EqualsNoCase(mime, "application/vnd.apple.mpegurl") ||
      StringUtils::EqualsNoCase(mime, "vnd.apple.mpegurl") ||
      StringUtils::EqualsNoCase(mime, "application/x-mpegURL") ||
      StringUtils::EqualsNoCase(mime, "application/dash+xml") ||
      StringUtils::EqualsNoCase(mime, "application/vnd.ms-sstr+xml"))
  {
    return true;
  }

  // Dyn path extensions
  if (m_item.IsType(".m3u8") || m_item.IsType(".mpd") || m_item.IsType(".ism") ||
      m_item.IsType(".isml"))
    return true;

  // Smoothstreaming urls may look like https://server/path/subpath.ism/manifest?foo=bar
  const std::string filename = m_item.GetDynURL().GetFileName();
  if (StringUtils::EndsWithNoCase(filename, ".ism/manifest") ||
      StringUtils::EndsWithNoCase(filename, ".isml/manifest"))
    return true;

  return false;
}

bool CVideoPlayer::Supports(EINTERLACEMETHOD method) const
{
  if (!m_processInfo)
    return false;
  return m_processInfo->Supports(method);
}

EINTERLACEMETHOD CVideoPlayer::GetDeinterlacingMethodDefault() const
{
  if (!m_processInfo)
    return EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
  return m_processInfo->GetDeinterlacingMethodDefault();
}

bool CVideoPlayer::Supports(ESCALINGMETHOD method) const
{
  return m_renderManager.Supports(method);
}

bool CVideoPlayer::Supports(ERENDERFEATURE feature) const
{
#ifndef HAVE_LIBPOSTPROC
  if (feature == ERENDERFEATURE::RENDERFEATURE_POSTPROCESS)
    return false;
#endif
  return m_renderManager.Supports(feature);
}

void CVideoPlayer::VideoParamsChange()
{
  m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
}

void CVideoPlayer::GetDebugInfo(DEBUG_INFO_PLAYER& info)
{
  info.audio = m_VideoPlayerAudio->GetPlayerInfo();
  info.video = m_VideoPlayerVideo->GetPlayerInfo();
  GetGeneralInfo(info.player);

  if (!m_HasVideo)
    return;

  const auto geometry =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Get();
  info.contentGeometry = StringUtils::Format(
      "cg: {} {} {:.0f}x{:.0f} at {:.0f},{:.0f}", geometry.label,
      KODI::VIDEO::GEOMETRY::GeometrySourceName(geometry.source), geometry.displayRect.Width(),
      geometry.displayRect.Height(), geometry.displayRect.x1, geometry.displayRect.y1);

  const std::string live = m_VideoPlayerVideo->GetContentGeometryInfo();
  if (!live.empty())
    info.contentGeometry += " | " + live;
}

void CVideoPlayer::UpdateClockSync(bool enabled)
{
  m_processInfo->SetRenderClockSync(enabled);
}

void CVideoPlayer::UpdateRenderInfo(CRenderInfo &info)
{
  m_processInfo->UpdateRenderInfo(info);
}

void CVideoPlayer::UpdateRenderBuffers(int queued, int discard, int free)
{
  m_processInfo->UpdateRenderBuffers(queued, discard, free);
}

void CVideoPlayer::UpdateGuiRender(bool gui)
{
  m_processInfo->SetGuiRender(gui);
}

void CVideoPlayer::UpdateVideoRender(bool video)
{
  m_processInfo->SetVideoRender(video);
}

// IDispResource interface
void CVideoPlayer::OnLostDisplay()
{
  CLog::Log(LOGINFO, "VideoPlayer: OnLostDisplay received");
  SuspendPresentation(SuspendReason::DISPLAY_LOST);
  FlushRenderer();
}

void CVideoPlayer::OnResetDisplay()
{
  if (!IsPresentationSuspended(SuspendReason::DISPLAY_LOST))
    return;

  CLog::Log(LOGINFO, "VideoPlayer: OnResetDisplay received");

  // The HDMI sink was closed with the display, so the format hold has the format to acquire again.
  if (IsPresentationSuspended(SuspendReason::AUDIO_FORMAT_CHANGE))
  {
    m_audioChainReady = false;
    m_audioFormatHoldRestart = true;
  }
  // Last: the player loop judges the hold as soon as it sees the display back
  ResumePresentation(SuspendReason::DISPLAY_LOST);
  m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_DISPLAY_RESET), 1);
}

bool CVideoPlayer::SuspendPresentation(SuspendReason reason)
{
  std::unique_lock lock(m_suspendSection);
  const unsigned held = m_suspendReasons;
  if (held & static_cast<unsigned>(reason))
    return false;

  m_suspendReasons = held | static_cast<unsigned>(reason);
  if (held == 0)
  {
    if (m_VideoPlayerAudio->IsInited())
      m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, true),
                                      1);
    if (m_VideoPlayerVideo->IsInited())
      m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, true),
                                      1);
    if (auto session = Platform())
      session->SetSpeed(0.0f);
    m_clock.Pause(true);
  }
  return true;
}

bool CVideoPlayer::ResumePresentation(SuspendReason reason)
{
  std::unique_lock lock(m_suspendSection);
  const unsigned held = m_suspendReasons;
  if (!(held & static_cast<unsigned>(reason)))
    return false;

  m_suspendReasons = held & ~static_cast<unsigned>(reason);
  if (m_suspendReasons == 0)
  {
    m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, false),
                                    1);
    m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, false),
                                    1);
    if (auto session = Platform())
      session->SetSpeed(m_processInfo->GetNewSpeed());
    m_clock.Pause(false);
  }
  return true;
}

bool CVideoPlayer::IsPresentationSuspended(SuspendReason reason) const
{
  return (m_suspendReasons & static_cast<unsigned>(reason)) != 0;
}

void CVideoPlayer::SendPresentationState(IDVDStreamPlayer& player)
{
  // Under the lock, so a suspension from the windowing thread cannot overtake this message
  std::unique_lock lock(m_suspendSection);
  player.SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, m_suspendReasons != 0),
                     1);
}

bool CVideoPlayer::HasPendingPlaybackRequest()
{
  static constexpr std::array requests{
      CDVDMsg::PLAYER_SEEK,        CDVDMsg::PLAYER_SEEK_CHAPTER,    CDVDMsg::PLAYER_SETSPEED,
      CDVDMsg::PLAYER_OPENFILE,    CDVDMsg::PLAYER_SET_STATE,       CDVDMsg::PLAYER_FRAME_ADVANCE,
      CDVDMsg::PLAYER_SET_PROGRAM, CDVDMsg::PLAYER_SET_AUDIOSTREAM, CDVDMsg::PLAYER_SET_VIDEOSTREAM,
  };
  return std::ranges::any_of(requests, [this](CDVDMsg::Message type)
                             { return m_messenger.GetPacketCount(type) > 0; });
}

void CVideoPlayer::HoldForAudioFormatChange()
{
  const int tenths = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_AUDIOOUTPUT_DELAYFORMATCHANGE);
  if (tenths <= 0)
    return;

  // A further change during a hold restarts it: the chain has a new format to acquire, and the
  // time already served was spent on the previous one.
  m_audioChainReady = false;
  m_audioFormatHoldTimer.Set(std::chrono::milliseconds(tenths * 100));
  if (!SuspendPresentation(SuspendReason::AUDIO_FORMAT_CHANGE))
    return;

  CLog::Log(LOGINFO, "VideoPlayer: holding playback {:.1f}s for the audio format change",
            static_cast<double>(tenths) / 10.0);

  if (m_VideoPlayerAudio->IsInited())
    m_VideoPlayerAudio->SendMessage(
        std::make_shared<CDVDMsgBool>(CDVDMsg::PLAYER_AUDIO_FORMAT_HOLD, true), 1);
}

void CVideoPlayer::ReleaseAudioFormatHold()
{
  if (!IsPresentationSuspended(SuspendReason::AUDIO_FORMAT_CHANGE))
    return;

  const char* why = m_audioChainReady.load()              ? "chain reported ready"
                    : m_audioFormatHoldTimer.IsTimePast() ? "timed out"
                                                          : "ended early";
  CLog::Log(LOGINFO, "VideoPlayer: audio format hold released after {:.1f}s ({})",
            static_cast<double>((m_audioFormatHoldTimer.GetInitialTimeoutValue() -
                                 m_audioFormatHoldTimer.GetTimeLeft())
                                    .count()) /
                1000.0,
            why);
  m_VideoPlayerAudio->SendMessage(
      std::make_shared<CDVDMsgBool>(CDVDMsg::PLAYER_AUDIO_FORMAT_HOLD, false), 1);
  ResumePresentation(SuspendReason::AUDIO_FORMAT_CHANGE);
  m_audioFormatHoldRestart = false;
  m_audioChainReady = false;
}

void CVideoPlayer::NotifyAudioChainReady()
{
  if (!m_audioChainReady.exchange(true))
    CLog::Log(LOGINFO, "VideoPlayer: audio chain reported ready");
}

void CVideoPlayer::UpdateFileItemStreamDetails(CFileItem& item, UpdateStreamDetails update)
{
  if (update == UpdateStreamDetails::UPDATE_IF_FLAGGED)
  {
    if (!m_updateStreamDetails)
      return;

    // For blurays
    item.SetProperty(ITEM::PROPERTY::UPDATE_STREAM_DETAILS, true);

    m_updateStreamDetails = false;
  }

  CLog::Log(LOGDEBUG, "CVideoPlayer: updating file item stream details with available streams");

  VideoStreamInfo videoInfo;
  AudioStreamInfo audioInfo;
  SubtitleStreamInfo subtitleInfo;
  CVideoInfoTag* info = item.GetVideoInfoTag();
  GetVideoStreamInfo(CURRENT_STREAM, videoInfo);
  info->m_streamDetails.SetStreams(videoInfo, m_processInfo->GetMaxTime() / 1000, audioInfo,
                                   subtitleInfo, CStreamDetail::MEDIA);

  //grab all the audio and subtitle info and save it

  for (int i = 0; i < GetAudioStreamCount(); i++)
  {
    GetAudioStreamInfo(i, audioInfo);
    info->m_streamDetails.AddStream(new CStreamDetailAudio(audioInfo, CStreamDetail::MEDIA));
  }

  for (int i = 0; i < GetSubtitleCount(); i++)
  {
    GetSubtitleStreamInfo(i, subtitleInfo);
    info->m_streamDetails.AddStream(new CStreamDetailSubtitle(subtitleInfo, CStreamDetail::MEDIA));
  }
}

//------------------------------------------------------------------------------
// content related methods
//------------------------------------------------------------------------------

void CVideoPlayer::UpdateContent()
{
  std::unique_lock lock(m_content.m_section);
  m_content.m_selectionStreams = m_SelectionStreams;
  m_content.m_programs = m_programs;
}

void CVideoPlayer::UpdateContentState()
{
  std::unique_lock lock(m_content.m_section);

  m_content.m_videoIndex = m_SelectionStreams.TypeIndexOf(
      StreamType::VIDEO, m_CurrentVideo.source, m_CurrentVideo.demuxerId, m_CurrentVideo.id);
  m_content.m_audioIndex = m_SelectionStreams.TypeIndexOf(
      StreamType::AUDIO, m_CurrentAudio.source, m_CurrentAudio.demuxerId, m_CurrentAudio.id);
  m_content.m_subtitleIndex =
      m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, m_CurrentSubtitle.source,
                                     m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id);

  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) &&
      m_content.m_videoIndex == -1 && m_content.m_audioIndex == -1)
  {
    std::shared_ptr<CDVDInputStreamNavigator> nav =
          std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);

    m_content.m_videoIndex = m_SelectionStreams.TypeIndexOf(StreamType::VIDEO, STREAM_SOURCE_NAV,
                                                            -1, nav->GetActiveAngle());
    m_content.m_audioIndex = m_SelectionStreams.TypeIndexOf(StreamType::AUDIO, STREAM_SOURCE_NAV,
                                                            -1, nav->GetActiveAudioStream());

    // only update the subtitle index in libdvdnav if the subtitle is provided by the dvd itself,
    // i.e. for external subtitles the index is always greater than the subtitlecount in dvdnav
    if (m_content.m_subtitleIndex < nav->GetSubTitleStreamCount())
    {
      m_content.m_subtitleIndex = m_SelectionStreams.TypeIndexOf(
          StreamType::SUBTITLE, STREAM_SOURCE_NAV, -1, nav->GetActiveSubtitleStream());
    }
  }

  // A hidden subtitle's stream is closed but it stays selected; carry the selection across.
  if (m_content.m_subtitleIndex >= 0)
    m_content.m_selectedSubtitleIndex = m_content.m_subtitleIndex;
  else if (m_content.m_selectedSubtitleIndex >= 0 &&
           m_content.m_selectedSubtitleIndex < m_SelectionStreams.CountType(StreamType::SUBTITLE))
    m_content.m_subtitleIndex = m_content.m_selectedSubtitleIndex;

  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
      m_State.menuType == MenuType::NATIVE)
  {
    // Update settings with changes made in bluray menu
    CVideoSettings settings{m_processInfo->GetVideoSettings()};
    settings.m_AudioStream = m_content.m_audioIndex;
    settings.m_SubtitleStream = m_content.m_subtitleIndex;
    m_processInfo->SetVideoSettings(settings);
  }
}

void CVideoPlayer::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  if (auto session = Platform())
  {
    const auto tracks = session->GetTracks();
    const int selected = streamId == CURRENT_STREAM ? 0 : streamId;
    if (selected >= 0 && selected < static_cast<int>(tracks.video.size()))
      info = tracks.video[selected];
    return;
  }
  std::unique_lock lock(m_content.m_section);

  if (streamId == CURRENT_STREAM)
    streamId = m_content.m_videoIndex;

  if (streamId < 0 || streamId > GetVideoStreamCount() - 1)
  {
    info.valid = false;
    return;
  }

  const SelectionStream& s = m_content.m_selectionStreams.Get(StreamType::VIDEO, streamId);

  info.language = s.language;

  if (!s.name.empty())
    info.name = s.name;

  m_renderManager.GetVideoRect(info.SrcRect, info.DestRect, info.VideoRect);

  info.valid = true;
  info.bitrate = s.bitrate;
  info.width = s.width;
  info.height = s.height;
  info.codecName = s.codec;
  info.videoAspectRatio = s.aspect_ratio;
  info.orientation = s.orientation;
  info.stereoMode = s.stereo_mode;
  info.flags = s.flags;
  info.hdrType = s.hdrType;
  if (info.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    if (info.hdrDetail.length() == 0)
      info.hdrDetail =
          s.dovi.dv_profile == 0 ? "" : std::to_string(static_cast<int>(s.dovi.dv_profile));
    // distinguish HDR10 from HLG base
    if (s.dovi.dv_profile == 8)
    {
      info.hdrDetail += ".";
      info.hdrDetail += std::to_string(static_cast<int>(s.dovi.dv_bl_signal_compatibility_id));
      if (s.dovi.dv_bl_signal_compatibility_id == 4)
        info.hdrTypeAlt = StreamHdrType::HDR_TYPE_HLG;
    }
  }
  else
  {
    info.hdrDetail = "";
    info.hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  }
  info.fpsRate = s.fpsRate;
  info.fpsScale = s.fpsScale;
}

int CVideoPlayer::GetVideoStreamCount() const
{
  if (auto session = Platform())
    return static_cast<int>(session->GetTracks().video.size());
  std::unique_lock lock(m_content.m_section);
  return m_content.m_selectionStreams.CountType(StreamType::VIDEO);
}

int CVideoPlayer::GetVideoStream() const
{
  if (auto session = Platform())
    return session->GetTracks().video.empty() ? -1 : 0;
  std::unique_lock lock(m_content.m_section);
  return m_content.m_videoIndex;
}

void CVideoPlayer::SetVideoStream(int iStream)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetVideoStream>(iStream));
  m_processInfo->GetVideoSettingsLocked().SetVideoStream(iStream);
  SynchronizeDemuxer();
  NotifyVideoUpdate();
}

void CVideoPlayer::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  if (auto session = Platform())
  {
    const auto tracks = session->GetTracks();
    const int selected = index == CURRENT_STREAM ? tracks.audioIndex : index;
    if (selected >= 0 && selected < static_cast<int>(tracks.audio.size()))
      info = tracks.audio[selected];
    return;
  }
  std::unique_lock lock(m_content.m_section);

  if (index == CURRENT_STREAM)
    index = m_content.m_audioIndex;

  if (index < 0 || index > GetAudioStreamCount() - 1)
  {
    info = AudioStreamInfo{};
    return;
  }

  const SelectionStream& s = m_content.m_selectionStreams.Get(StreamType::AUDIO, index);
  info.language = s.language;
  info.name = s.name;

  if (s.type == StreamType::NONE)
    info.name += " (Invalid)";

  info.valid = true;
  info.bitrate = s.bitrate;
  info.channels = s.channels;
  info.codecName = s.codec;
  info.codecDesc = s.codecDesc;
  info.flags = s.flags;
}

int CVideoPlayer::GetAudioStreamCount() const
{
  if (auto session = Platform())
    return static_cast<int>(session->GetTracks().audio.size());
  std::unique_lock lock(m_content.m_section);
  return m_content.m_selectionStreams.CountType(StreamType::AUDIO);
}

int CVideoPlayer::GetAudioStream()
{
  if (auto session = Platform())
    return session->GetTracks().audioIndex;
  std::unique_lock lock(m_content.m_section);
  return m_content.m_audioIndex;
}

void CVideoPlayer::SetAudioStream(int iStream)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetAudioStream>(iStream));
  m_processInfo->GetVideoSettingsLocked().SetAudioStream(iStream);
  SynchronizeDemuxer();
  NotifyAudioUpdate();
}

void CVideoPlayer::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  if (auto session = Platform())
  {
    const auto tracks = session->GetTracks();
    const int selected = index == CURRENT_STREAM ? tracks.subtitleIndex : index;
    if (selected >= 0 && selected < static_cast<int>(tracks.subtitles.size()))
      info = tracks.subtitles[selected];
    return;
  }
  std::unique_lock lock(m_content.m_section);

  if (index == CURRENT_STREAM)
    index = m_content.m_subtitleIndex;

  if (index < 0 || index > GetSubtitleCount() - 1)
  {
    info = SubtitleStreamInfo{};
    return;
  }

  const SelectionStream& s = m_content.m_selectionStreams.Get(StreamType::SUBTITLE, index);
  info.name = s.name;

  if (s.type == StreamType::NONE)
    info.name += "(Invalid)";

  info.valid = true;
  info.language = s.language;
  info.codecName = s.codec;
  info.codecDesc = s.codecDesc;
  info.flags = s.flags;
  info.isExternal = STREAM_SOURCE_MASK(s.source) == STREAM_SOURCE_DEMUX_SUB ||
                    STREAM_SOURCE_MASK(s.source) == STREAM_SOURCE_TEXT;
}

void CVideoPlayer::SetSubtitle(int iStream)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetSubtitleStream>(iStream));
  m_processInfo->GetVideoSettingsLocked().SetSubtitleStream(iStream);
  NotifySubtitleUpdate(SubtitleChange::FLAG_STREAMINFO_CHANGE);
}

int CVideoPlayer::GetSubtitleCount() const
{
  if (auto session = Platform())
    return static_cast<int>(session->GetTracks().subtitles.size());
  std::unique_lock lock(m_content.m_section);
  return m_content.m_selectionStreams.CountType(StreamType::SUBTITLE);
}

int CVideoPlayer::GetSubtitle()
{
  if (auto session = Platform())
    return session->GetTracks().subtitleIndex;
  std::unique_lock lock(m_content.m_section);
  return m_content.m_subtitleIndex;
}

int CVideoPlayer::GetPrograms(std::vector<ProgramInfo>& programs)
{
  std::unique_lock lock(m_content.m_section);
  programs = m_programs;
  return programs.size();
}

void CVideoPlayer::SetProgram(int progId)
{
  m_messenger.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SET_PROGRAM, progId));
}

int CVideoPlayer::GetProgramsCount() const
{
  std::unique_lock lock(m_content.m_section);
  return m_programs.size();
}

void CVideoPlayer::SetUpdateStreamDetails()
{
  m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_SET_UPDATE_STREAM_DETAILS));
}

// Temporary: names the player by its streams, from the v14 playlist id the item was started
// with, until the playlist rewrite announces the player's properties.
KODI::MEDIA::Streams CVideoPlayer::AnnouncedStreams() const
{
  return KODI::PLAYLIST::StreamsFromId(
      static_cast<KODI::PLAYLIST::Id>(m_item.GetProperty("playlist_type_hint").asInteger32(-1)));
}

void CVideoPlayer::NotifySubtitleUpdate(int flags)
{
  ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged changed{.streams = AnnouncedStreams()};
  if ((flags & SubtitleChange::FLAG_STATUS_CHANGE) != 0)
  {
    changed.subtitleEnabled = m_processInfo->GetVideoSettings().m_SubtitleOn;
  }
  if ((flags & SubtitleChange::FLAG_STREAMINFO_CHANGE) != 0)
  {
    const int stream = m_processInfo->GetVideoSettings().m_SubtitleStream;
    SubtitleStreamInfo info;
    GetSubtitleStreamInfo(stream, info);
    if (!info.valid)
    {
      // Only proceed if we're also sending status change
      if ((flags & SubtitleChange::FLAG_STATUS_CHANGE) == 0)
        return;
    }
    else
    {
      // Only add stream info if valid
      CVariant contentEntry(CVariant::VariantTypeObject);
      contentEntry["index"] = stream;
      contentEntry["codec"] = info.codecDesc;
      contentEntry["isdefault"] = (info.flags & StreamFlags::FLAG_DEFAULT) != 0;
      contentEntry["isforced"] = (info.flags & StreamFlags::FLAG_FORCED) != 0;
      contentEntry["isimpaired"] = (info.flags & StreamFlags::FLAG_HEARING_IMPAIRED) != 0;
      contentEntry["language"] = info.language.ToString();
      contentEntry["name"] = info.name;
      changed.currentSubtitle = contentEntry;
    }
  }
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::PlayerEvent{changed});
}

void CVideoPlayer::NotifyAudioUpdate()
{
  AudioStreamInfo info;
  const int stream = m_processInfo->GetVideoSettings().m_AudioStream;
  GetAudioStreamInfo(stream, info);
  if (!info.valid)
    return;
  CVariant contentEntry(CVariant::VariantTypeObject);
  contentEntry["index"] = stream;
  contentEntry["bitrate"] = info.bitrate;
  contentEntry["channels"] = info.channels;
  contentEntry["codec"] = info.codecDesc;
  contentEntry["isdefault"] = (info.flags & StreamFlags::FLAG_DEFAULT) != 0;
  contentEntry["isimpaired"] = (info.flags & StreamFlags::FLAG_VISUAL_IMPAIRED) != 0;
  contentEntry["isoriginal"] = (info.flags & StreamFlags::FLAG_ORIGINAL) != 0;
  contentEntry["language"] = info.language.ToString();
  contentEntry["name"] = info.name;
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged{
          .streams = AnnouncedStreams(), .currentAudioStream = contentEntry}});
}

void CVideoPlayer::NotifyVideoUpdate()
{
  VideoStreamInfo info;
  const int stream = m_processInfo->GetVideoSettings().m_VideoStream;
  GetVideoStreamInfo(stream, info);
  if (!info.valid)
    return;
  CVariant contentEntry(CVariant::VariantTypeObject);
  contentEntry["index"] = stream;
  contentEntry["codec"] = info.codecName;
  contentEntry["height"] = info.height;
  contentEntry["width"] = info.width;
  contentEntry["language"] = info.language.ToString();
  contentEntry["name"] = info.name;
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::PlayerEvent{ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged{
          .streams = AnnouncedStreams(), .currentVideoStream = contentEntry}});
}
