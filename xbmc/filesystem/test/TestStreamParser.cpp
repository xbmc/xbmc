/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/DiscDirectory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "filesystem/bluray/StreamParser.h"
#include "utils/StreamDetails.h"

#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <libbluray/bluray.h>

using namespace XFILE;
using namespace std::chrono_literals;

namespace
{
StreamInformation MakeStream(ENCODING_TYPE coding, unsigned int pid, std::string language)
{
  StreamInformation stream;
  stream.coding = coding;
  stream.packetIdentifier = pid;
  stream.language = std::move(language);
  return stream;
}

// A single clip carrying every stream of the disc's main feature, as the .clpi describes it.
ClipInformation MakeClip(unsigned int clip)
{
  ClipInformation clipInfo{clip, "M2TS"};
  clipInfo.streamsRead = true;

  ProgramInformation program;
  StreamInformation video{MakeStream(ENCODING_TYPE::VIDEO_H264, 0x1011, "")};
  video.aspect = ASPECT_RATIO::RATIO_16_9; // only the .clpi carries this
  program.streams.emplace_back(std::move(video));
  program.streams.emplace_back(MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng"));
  program.streams.emplace_back(MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "jpn"));
  program.streams.emplace_back(MakeStream(ENCODING_TYPE::SUB_PG, 0x1200, "eng"));
  program.streams.emplace_back(MakeStream(ENCODING_TYPE::SUB_PG, 0x1201, "fra"));
  program.streams.emplace_back(MakeStream(ENCODING_TYPE::SUB_PG, 0x1202, "jpn"));
  clipInfo.programs.emplace_back(std::move(program));

  return clipInfo;
}

// A playlist of that clip exposing only the streams given, in stream number order.
BlurayPlaylistInformation MakePlaylist(unsigned int playlist,
                                       unsigned int clip,
                                       const std::vector<StreamInformation>& audioStreams,
                                       const std::vector<StreamInformation>& subtitleStreams)
{
  BlurayPlaylistInformation info;
  info.playlist = playlist;
  info.duration = 2h;
  info.clipStreamsRead = true;

  PlayItemInformation playItem;
  playItem.outTime = 2h;
  playItem.angleClips.emplace_back(clip, "M2TS");
  playItem.videoStreams.emplace_back(MakeStream(ENCODING_TYPE::VIDEO_H264, 0x1011, ""));
  playItem.audioStreams = audioStreams;
  playItem.presentationGraphicStreams = subtitleStreams;
  info.playItems.emplace_back(std::move(playItem));

  info.clips.emplace_back(MakeClip(clip));

  return info;
}

std::vector<std::string> AudioLanguagesOf(const PlaylistInformation& p)
{
  std::vector<std::string> languages;
  for (const auto& stream : p.audioStreams)
    languages.emplace_back(stream.language.ToString());
  return languages;
}

std::vector<std::string> SubtitleLanguagesOf(const PlaylistInformation& p)
{
  std::vector<std::string> languages;
  for (const auto& stream : p.pgStreams)
    languages.emplace_back(stream.language.ToString());
  return languages;
}
} // namespace

TEST(TestStreamParser, AStreamDeclaringNoLanguageArrivesAsUndetermined)
{
  // A disc states each stream's language in three bytes of its clip information, so a playlist
  // carries whatever was authored there - and those values reach interfaces that promise BCP 47.
  // Text naming no language is taken as und rather than passed on as though it were a language.
  const std::vector<StreamInformation> audio{
      MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng"),
      MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "xxx"),
      MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1102, "und")};
  const std::vector<StreamInformation> subtitles{MakeStream(ENCODING_TYPE::SUB_PG, 0x1200, "zzz"),
                                                 MakeStream(ENCODING_TYPE::SUB_PG, 0x1201, "fra")};

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(MakePlaylist(33, 30, audio, subtitles), p, {},
                                                  StreamDetails::INCLUDE);

  EXPECT_EQ(AudioLanguagesOf(p), (std::vector<std::string>{"en", "und", "und"}));
  EXPECT_EQ(SubtitleLanguagesOf(p), (std::vector<std::string>{"und", "fr"}));
}

TEST(TestStreamParser, StreamsComeFromThePlaylistNotTheSharedClip)
{
  // Two playlists of the same feature share a clip but expose different streams - the second is
  // the Japanese cut, starting on Japanese audio and subtitles. Describing them from the clip's
  // program list would give both every stream the m2ts carries, making the versions
  // indistinguishable and reporting the wrong stream as each one's default.
  const std::vector<StreamInformation> allAudio{
      MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng"),
      MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "jpn")};
  const std::vector<StreamInformation> allSubtitles{
      MakeStream(ENCODING_TYPE::SUB_PG, 0x1200, "eng"),
      MakeStream(ENCODING_TYPE::SUB_PG, 0x1201, "fra"),
      MakeStream(ENCODING_TYPE::SUB_PG, 0x1202, "jpn")};

  PlaylistInformation english;
  CStreamParser::ConvertBlurayPlaylistInformation(MakePlaylist(33, 30, allAudio, allSubtitles),
                                                  english, {}, StreamDetails::INCLUDE);

  EXPECT_EQ(AudioLanguagesOf(english), (std::vector<std::string>{"en", "ja"}));
  EXPECT_EQ(SubtitleLanguagesOf(english), (std::vector<std::string>{"en", "fr", "ja"}));

  const std::vector<StreamInformation> japaneseAudio{
      MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "jpn"),
      MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng")};
  const std::vector<StreamInformation> japaneseSubtitles{
      MakeStream(ENCODING_TYPE::SUB_PG, 0x1202, "jpn"),
      MakeStream(ENCODING_TYPE::SUB_PG, 0x1200, "eng")};

  PlaylistInformation japanese;
  CStreamParser::ConvertBlurayPlaylistInformation(
      MakePlaylist(20, 30, japaneseAudio, japaneseSubtitles), japanese, {}, StreamDetails::INCLUDE);

  EXPECT_EQ(AudioLanguagesOf(japanese), (std::vector<std::string>{"ja", "en"}));
  EXPECT_EQ(SubtitleLanguagesOf(japanese), (std::vector<std::string>{"ja", "en"}));
}

TEST(TestStreamParser, ThePresentedStreamsAreRecordedByPacketIdentifier)
{
  // Streams alike in language and coding (eg. a commentary and the main mix) are told apart by
  // packet identifier - only those of the audio and subtitle streams the playlist presents, and
  // without the clip's stream information, as when a disc is first examined
  const std::vector<StreamInformation> audio{MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "eng"),
                                             MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1102, "eng")};
  const std::vector<StreamInformation> subtitles{MakeStream(ENCODING_TYPE::SUB_PG, 0x1201, "fra")};

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(MakePlaylist(33, 30, audio, subtitles), p, {},
                                                  StreamDetails::DEFER);

  EXPECT_EQ(p.presentedStreams, (std::set<unsigned int>{0x1101, 0x1102, 0x1201}));
}

TEST(TestStreamParser, ThePresentedStreamsOfEveryPlayItemAreRecorded)
{
  // The streams are described from the longest play item, but a shorter one can present others
  BlurayPlaylistInformation b{
      MakePlaylist(33, 30, {MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "eng")}, {})};
  PlayItemInformation intro;
  intro.outTime = 1min;
  intro.angleClips.emplace_back(31, "M2TS");
  intro.audioStreams = {MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1102, "eng")};
  intro.presentationGraphicStreams = {MakeStream(ENCODING_TYPE::SUB_PG, 0x1201, "fra")};
  b.playItems.insert(b.playItems.begin(), std::move(intro));
  b.clips.emplace_back(MakeClip(31));

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(b, p, {}, StreamDetails::DEFER);

  EXPECT_EQ(p.audioStreams.size(), 1U);
  EXPECT_EQ(p.presentedStreams, (std::set<unsigned int>{0x1101, 0x1102, 0x1201}));
}

TEST(TestStreamParser, ClipsFollowingOnFromTheOneBeforeAreCounted)
{
  const auto continuousJoins{
      [](const std::vector<std::pair<std::chrono::milliseconds, std::chrono::milliseconds>>& times)
      {
        BlurayPlaylistInformation b;
        for (const auto& [inTime, outTime] : times)
        {
          PlayItemInformation& playItem{b.playItems.emplace_back()};
          playItem.inTime = inTime;
          playItem.outTime = outTime;
        }

        PlaylistInformation p;
        CStreamParser::ConvertBlurayPlaylistInformation(b, p, {}, StreamDetails::DEFER);
        return p.continuousJoins;
      }};

  EXPECT_EQ(continuousJoins({{10s, 20s}}), 0U);
  EXPECT_EQ(continuousJoins({{10s, 20s}, {20s, 50s}, {50s, 90s}}), 2U);
  EXPECT_EQ(continuousJoins({{20s, 50s}, {50s, 90s}, {10s, 20s}}), 1U);
  EXPECT_EQ(continuousJoins({{10s, 20s}, {10s, 20s}}), 0U);
}

TEST(TestStreamParser, TheFirstStreamOfEachTypeIsFlaggedAsTheDefault)
{
  // A player starts with audio stream number 1 and presentation graphic stream number 1, so those
  // are the streams the disc expects playback to begin with
  const std::vector<StreamInformation> audio{
      MakeStream(ENCODING_TYPE::AUDIO_AC3, 0x1101, "jpn"),
      MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng")};
  const std::vector<StreamInformation> subtitles{MakeStream(ENCODING_TYPE::SUB_PG, 0x1202, "jpn"),
                                                 MakeStream(ENCODING_TYPE::SUB_PG, 0x1200, "eng")};

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(MakePlaylist(20, 30, audio, subtitles), p, {},
                                                  StreamDetails::INCLUDE);

  ASSERT_EQ(p.audioStreams.size(), 2U);
  EXPECT_TRUE(p.audioStreams[0].flags & StreamFlags::FLAG_DEFAULT);
  EXPECT_FALSE(p.audioStreams[1].flags & StreamFlags::FLAG_DEFAULT);

  ASSERT_EQ(p.pgStreams.size(), 2U);
  EXPECT_TRUE(p.pgStreams[0].flags & StreamFlags::FLAG_DEFAULT);
  EXPECT_FALSE(p.pgStreams[1].flags & StreamFlags::FLAG_DEFAULT);
}

TEST(TestStreamParser, SecondaryVideoMarksAPictureInPicturePresentation)
{
  const std::vector<StreamInformation> audio{
      MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng")};

  BlurayPlaylistInformation feature{MakePlaylist(100, 30, audio, {})};
  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(feature, p, {}, StreamDetails::INCLUDE);
  EXPECT_FALSE(p.hasSecondaryVideo);

  // An in-movie experience carries a second video stream to show over the film. Kodi does not play
  // it, so it is not added as a stream of the playlist - it only marks what the playlist is.
  BlurayPlaylistInformation inMovieExperience{MakePlaylist(101, 30, audio, {})};
  inMovieExperience.playItems[0].secondaryVideoStreams.emplace_back(
      MakeStream(ENCODING_TYPE::VIDEO_VC1, 0x1b00, ""));

  PlaylistInformation pip;
  CStreamParser::ConvertBlurayPlaylistInformation(inMovieExperience, pip, {},
                                                  StreamDetails::INCLUDE);
  EXPECT_TRUE(pip.hasSecondaryVideo);
  EXPECT_EQ(pip.videoStreams.size(), p.videoStreams.size());
}

TEST(TestStreamParser, DolbyVisionStreamMarksTheEnhancementLayer)
{
  const std::vector<StreamInformation> audio{
      MakeStream(ENCODING_TYPE::AUDIO_DTSHD_MASTER, 0x1100, "eng")};

  BlurayPlaylistInformation hdr10{MakePlaylist(555, 30, audio, {})};
  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(hdr10, p, {}, StreamDetails::INCLUDE);
  EXPECT_FALSE(p.hasDolbyVision);

  BlurayPlaylistInformation dolbyVision{MakePlaylist(0, 30, audio, {})};
  dolbyVision.playItems[0].dolbyVisionStreams.emplace_back(
      MakeStream(ENCODING_TYPE::VIDEO_HEVC, 0x1015, ""));

  PlaylistInformation dv;
  CStreamParser::ConvertBlurayPlaylistInformation(dolbyVision, dv, {}, StreamDetails::INCLUDE);
  EXPECT_TRUE(dv.hasDolbyVision);
}

TEST(TestStreamParser, PlaylistWithoutAStreamNumberTableFallsBackToTheClip)
{
  // A stream number table is expected of a conforming playlist, but if it is missing the clip's
  // program list is all there is to describe the playlist with
  BlurayPlaylistInformation b{MakePlaylist(33, 30, {}, {})};
  b.playItems[0].videoStreams.clear();

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(b, p, {}, StreamDetails::INCLUDE);

  EXPECT_EQ(AudioLanguagesOf(p), (std::vector<std::string>{"en", "ja"}));
  EXPECT_EQ(SubtitleLanguagesOf(p), (std::vector<std::string>{"en", "fr", "ja"}));

  // Nothing has been read when stream details are deferred, so there is nothing to fall back to
  PlaylistInformation deferred;
  CStreamParser::ConvertBlurayPlaylistInformation(b, deferred, {}, StreamDetails::DEFER);
  EXPECT_TRUE(deferred.audioStreams.empty());
  EXPECT_TRUE(deferred.pgStreams.empty());
}

TEST(TestStreamParser, AspectRatioComesFromTheClipWhenTheM2TSHasNotBeenAnalysed)
{
  // The aspect ratio is carried by the .clpi's program information and not by the play item's
  // stream number table, so the video stream the table describes has to pick it up from the clip
  BlurayPlaylistInformation b{MakePlaylist(100, 30, {}, {})};

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(b, p, {}, StreamDetails::INCLUDE);

  ASSERT_EQ(p.videoStreams.size(), 1U);
  EXPECT_FLOAT_EQ(p.videoStreams[0].videoAspectRatio, 16.0f / 9.0f);
}

TEST(TestStreamParser, TheM2TSDisplayAspectRatioIsPreferredToTheClipsFrameFlag)
{
  // 2.35:1 anamorphically encoded in a 1920x1080 frame - the .clpi can only say the frame is 16:9,
  // so the ratio the elementary stream signals is the one to report
  BlurayPlaylistInformation b{MakePlaylist(100, 30, {}, {})};

  auto video{std::make_shared<TSVideoStreamInfo>()};
  video->pid = 0x1011;
  video->streamType = ENCODING_TYPE::VIDEO_H264;
  video->width = 1920;
  video->height = 1080;
  video->sampleAspectRatio = 4.0f / 3.0f;

  const StreamMap streams{{video->pid, video}};

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(b, p, streams, StreamDetails::INCLUDE);

  ASSERT_EQ(p.videoStreams.size(), 1U);
  EXPECT_FLOAT_EQ(p.videoStreams[0].videoAspectRatio, 1920.0f / 1080.0f * 4.0f / 3.0f);

  // A stream that signals no sample aspect ratio falls back to the clip's frame flag
  video->sampleAspectRatio = 0.0f;

  PlaylistInformation unsignalled;
  CStreamParser::ConvertBlurayPlaylistInformation(b, unsignalled, streams, StreamDetails::INCLUDE);

  ASSERT_EQ(unsignalled.videoStreams.size(), 1U);
  EXPECT_FLOAT_EQ(unsignalled.videoStreams[0].videoAspectRatio, 16.0f / 9.0f);
}

TEST(TestStreamParser, FrameSizeComesFromThePlaylistWhereTheAnalysisFoundNone)
{
  // As where the m2ts has not been analysed, while the rest of the analysis is kept
  BlurayPlaylistInformation b{MakePlaylist(100, 30, {}, {})};
  b.playItems[0].videoStreams[0].coding = ENCODING_TYPE::VIDEO_HEVC;
  b.playItems[0].videoStreams[0].format = BLURAY_VIDEO_FORMAT_2160P;

  auto video{std::make_shared<TSVideoStreamInfo>()};
  video->pid = 0x1011;
  video->streamType = ENCODING_TYPE::VIDEO_HEVC;
  video->hdr10 = true;
  const StreamMap streams{{video->pid, video}};

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(b, p, streams, StreamDetails::INCLUDE);
  ASSERT_EQ(p.videoStreams.size(), 1U);
  EXPECT_EQ(p.videoStreams[0].width, 3840);
  EXPECT_EQ(p.videoStreams[0].height, 2160);
  EXPECT_EQ(p.videoStreams[0].codecName, "hevc");
  EXPECT_EQ(p.videoStreams[0].hdrType, StreamHdrType::HDR_TYPE_HDR10);

  // but not where it found one
  video->width = 3996;
  video->height = 2160;
  PlaylistInformation analysed;
  CStreamParser::ConvertBlurayPlaylistInformation(b, analysed, streams, StreamDetails::INCLUDE);
  ASSERT_EQ(analysed.videoStreams.size(), 1U);
  EXPECT_EQ(analysed.videoStreams[0].width, 3996);
}

namespace
{
// The video stream of a playlist whose m2ts analysis found these kinds of HDR metadata and this
// transfer function
VideoStreamInfo AnalysedVideo(bool hdr10,
                              bool hdr10Plus,
                              bool dolbyVision,
                              unsigned int transfer = TRANSFER_UNSPECIFIED)
{
  const auto analysis{std::make_shared<TSVideoStreamInfo>()};
  analysis->pid = 0x1011;
  analysis->streamType = ENCODING_TYPE::VIDEO_HEVC;
  analysis->hdr10 = hdr10;
  analysis->hdr10Plus = hdr10Plus;
  analysis->dolbyVision = dolbyVision;
  analysis->transferCharacteristics = transfer;

  PlaylistInformation p;
  CStreamParser::ConvertBlurayPlaylistInformation(MakePlaylist(1, 30, {}, {}), p,
                                                  {{0x1011, analysis}}, StreamDetails::INCLUDE);
  EXPECT_EQ(p.videoStreams.size(), 1u);
  return p.videoStreams.empty() ? VideoStreamInfo{} : p.videoStreams[0];
}

std::pair<StreamHdrType, StreamHdrType> HdrTypes(const VideoStreamInfo& video)
{
  return {video.hdrType, video.hdrTypeAlt};
}
} // namespace

TEST(TestStreamParser, Hdr10PlusIsReportedAsForAFile)
{
  using enum StreamHdrType;

  // As the scan of the same stream in a file stores it: HDR10+ is the HDR type of an HDR10
  // stream, and the second HDR type of a Dolby Vision one
  EXPECT_EQ(HdrTypes(AnalysedVideo(true, true, false)),
            std::pair(HDR_TYPE_HDR10PLUS, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(true, true, true)),
            std::pair(HDR_TYPE_DOLBYVISION, HDR_TYPE_HDR10PLUS));

  // HDR10+ metadata alone, of a stream neither PQ nor with mastering display metadata, is no HDR
  // type, as for a file (it made the stream HDR10 before)
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, true, false)), std::pair(HDR_TYPE_NONE, HDR_TYPE_NONE));

  // Without it nothing changes
  EXPECT_EQ(HdrTypes(AnalysedVideo(true, false, false)), std::pair(HDR_TYPE_HDR10, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, false, true)),
            std::pair(HDR_TYPE_DOLBYVISION, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, false, false)), std::pair(HDR_TYPE_NONE, HDR_TYPE_NONE));
}

TEST(TestStreamParser, TheTransferFunctionTellsTheHdrTypeAsForAFile)
{
  using enum StreamHdrType;

  // As the scan of the same stream in a file takes it: a PQ stream is HDR10 without HDR metadata,
  // and an HLG one is HLG, even with a mastering display colour volume
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, false, false, TRANSFER_PQ)),
            std::pair(HDR_TYPE_HDR10, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, false, false, TRANSFER_HLG)),
            std::pair(HDR_TYPE_HLG, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(true, false, false, TRANSFER_HLG)),
            std::pair(HDR_TYPE_HLG, HDR_TYPE_NONE));

  // HDR10+ makes a PQ stream HDR10+, and is ignored on an HLG one, as for a file
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, true, false, TRANSFER_PQ)),
            std::pair(HDR_TYPE_HDR10PLUS, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, true, false, TRANSFER_HLG)),
            std::pair(HDR_TYPE_HLG, HDR_TYPE_NONE));

  // Dolby Vision comes first
  EXPECT_EQ(HdrTypes(AnalysedVideo(true, true, true, TRANSFER_PQ)),
            std::pair(HDR_TYPE_DOLBYVISION, HDR_TYPE_HDR10PLUS));

  // Another transfer function, such as BT.709's, leaves the type to the HDR metadata
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, false, false, 1)),
            std::pair(HDR_TYPE_NONE, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(true, false, false, 1)),
            std::pair(HDR_TYPE_HDR10, HDR_TYPE_NONE));
  EXPECT_EQ(HdrTypes(AnalysedVideo(false, true, false, 1)),
            std::pair(HDR_TYPE_NONE, HDR_TYPE_NONE));
}

TEST(TestStreamParser, StreamDetailsKeepTheSecondHdrType)
{
  PlaylistInformation p;
  p.duration = 2h;
  p.videoStreams.emplace_back(AnalysedVideo(true, true, true));
  AudioStreamInfo audio;
  audio.valid = true;
  audio.codecName = "truehd";
  p.audioStreams.emplace_back(audio);

  CStreamDetails details;
  CDiscDirectory::SetStreamDetails(p, details);

  EXPECT_EQ(details.GetVideoHdrType(), "dolbyvision");
  EXPECT_EQ(details.GetVideoHdrType(0, true), "hdr10plus");
  EXPECT_EQ(details.GetVideoDuration(), 7200);
  EXPECT_EQ(details.GetAudioCodec(), "truehd");

  // The database keeps one HDR type for each video stream, so the second type is a virtual stream
  // of its own too, after the first, as for a file
  ASSERT_EQ(details.GetVideoStreamCount(), 2);
  EXPECT_EQ(details.GetVideoHdrType(1), "dolbyvision");
  EXPECT_EQ(details.GetVideoHdrType(2), "hdr10plus");
  EXPECT_EQ(details.GetVideoDuration(2), 7200);

  // and without a second type there is one video stream
  p.videoStreams = {AnalysedVideo(true, true, false)};
  CDiscDirectory::SetStreamDetails(p, details);
  EXPECT_EQ(details.GetVideoStreamCount(), 1);
  EXPECT_EQ(details.GetVideoHdrType(1), "hdr10plus");
}

TEST(TestStreamParser, StreamDetailsOfAPlaylistWithoutVideoReplaceThoseBefore)
{
  PlaylistInformation p;
  p.duration = 2h;
  p.videoStreams.emplace_back(AnalysedVideo(true, true, true));
  AudioStreamInfo audio;
  audio.valid = true;
  audio.codecName = "truehd";
  p.audioStreams.emplace_back(audio);

  CStreamDetails details;
  CDiscDirectory::SetStreamDetails(p, details);
  ASSERT_EQ(details.GetVideoStreamCount(), 2);

  // Neither the video nor the audio before are kept with those of a playlist without video
  PlaylistInformation audioOnly;
  audioOnly.duration = 1h;
  audio.codecName = "ac3";
  audioOnly.audioStreams.emplace_back(audio);
  CDiscDirectory::SetStreamDetails(audioOnly, details);
  EXPECT_EQ(details.GetVideoStreamCount(), 0);
  EXPECT_EQ(details.GetAudioStreamCount(), 1);
  EXPECT_EQ(details.GetAudioCodec(), "ac3");
}
