/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "filesystem/File.h"
#include "language/Language.h"
#include "language/LanguageTag.h"
#include "language/i18n/LanguageTable.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/Archive.h"
#include "utils/SortUtils.h"
#include "utils/StreamDetails.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/XMLUtils.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/geometry/EffectiveGeometry.h"
#include "video/geometry/GeometrySettings.h"
#include "video/geometry/test/GeometryTestHelpers.h"

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using KODI::LANGUAGE::CLanguageTag;

namespace
{
// Loading still uses TinyXML1
bool LoadSaved(CVideoInfoTag& details, const CXBMCTinyXML2& saved)
{
  CXBMCTinyXML doc;
  doc.Parse(XMLUtils::NodeStringSerialization(saved.RootElement(),
                                              XMLUtils::SerializationFormat::COMPACT));
  return details.Load(doc.RootElement(), true, false);
}
} // namespace

TEST(TestVideoInfoTag, SaveNfoVersion)
{
  for (const auto* root : {"movie", "tvshow", "episodedetails", "musicvideo"})
  {
    SCOPED_TRACE(root);
    CVideoInfoTag details;
    CXBMCTinyXML2 doc;
    ASSERT_TRUE(details.Save(&doc, root));
    ASSERT_NE(nullptr, doc.RootElement());
    EXPECT_STREQ(root, doc.RootElement()->Value());
    EXPECT_STREQ("0", doc.RootElement()->Attribute("version"));
    int version = -1;
    EXPECT_EQ(tinyxml2::XML_SUCCESS, doc.RootElement()->QueryIntAttribute("version", &version));
    EXPECT_EQ(0, version);

    CXBMCTinyXML2 containerDoc;
    tinyxml2::XMLElement* container = containerDoc.NewElement("videodb");
    containerDoc.InsertEndChild(container);
    ASSERT_TRUE(details.Save(container, root));
    EXPECT_EQ(nullptr, container->Attribute("version"));
    EXPECT_TRUE(
        XMLUtils::AreNodesSerializationsEqual(doc.RootElement(), container->FirstChildElement()));
  }
}

TEST(TestVideoInfoTag, SaveUnrelatedRootWithoutNfoVersion)
{
  CVideoInfoTag details;
  CXBMCTinyXML2 doc;
  ASSERT_TRUE(details.Save(&doc, "details"));
  ASSERT_NE(nullptr, doc.RootElement());
  EXPECT_EQ(nullptr, doc.RootElement()->Attribute("version"));
}

namespace
{
CVideoInfoTag PopulatedTag()
{
  CVideoInfoTag details;
  details.SetTitle("Tom & Jerry's \"Café\"");
  details.SetOriginalTitle("Original title");
  details.SetShowTitle("Show title");
  details.SetSortTitle("Sort title");
  details.SetRating(7.5f, 100, "imdb", true);
  details.SetRating(8.0f, 50, "tmdb");
  details.SetUserrating(9);
  details.m_EpBookmark.timeInSeconds = 60.0;
  details.m_EpBookmark.totalTimeInSeconds = 120.0;
  details.m_EpBookmark.playerState = "<state><subtitle>1</subtitle></state>";
  details.m_iTop250 = 12;
  details.m_iSeason = 2;
  details.m_iEpisode = 3;
  details.m_iSpecialSortSeason = 4;
  details.m_iSpecialSortEpisode = 5;
  details.SetPlotOutline("Outline");
  details.SetPlot("Plot");
  details.SetTagLine("Tagline");
  details.SetDuration(1320);
  details.m_strPictureURL.SetData(R"(<thumb aspect="poster" preview="p1.jpg">1.jpg</thumb>)"
                                  R"(<thumb aspect="banner">2.jpg</thumb>)");
  details.m_fanart.m_xml =
      R"(<fanart url="http://f/"><thumb preview="p.jpg">f.jpg</thumb></fanart>)";
  details.SetMPAARating("Rated R");
  details.SetPlayCount(2);
  details.m_lastPlayed = CDateTime(2020, 1, 2, 3, 4, 5);
  details.SetFile("file.mkv");
  details.SetPath("/videos/");
  details.SetFileNameAndPath("/videos/file.mkv");
  details.SetBasePath("/videos/file.mkv");
  details.SetEpisodeGuide(R"(<episodeguide><url cache="e.json">http://e/</url></episodeguide>)");
  details.SetUniqueID("tt0000001", "imdb", true);
  details.SetUniqueID("42", "tmdb");
  details.SetGenre({"Drama", "Comedy"});
  details.SetCountry({"Germany"});
  details.SetSet("A set");
  details.SetSetOverview("Set overview");
  details.SetTags({"Tag"});
  details.GetAssetInfo().SetTitle("Director's cut");
  details.GetAssetInfo().SetId(40400);
  details.GetAssetInfo().SetType(VideoAssetType::VERSION);
  details.SetHasVideoVersions(true);
  details.SetIsDefaultVideoVersion(true);
  details.SetWritingCredits({"Writer"});
  details.SetDirector({"Director"});
  details.SetPremiered(CDateTime(2001, 2, 3, 0, 0, 0));
  details.SetStatus("Ended");
  details.SetProductionCode("P1");
  details.m_firstAired = CDateTime(2001, 2, 4, 0, 0, 0);
  details.SetStudio({"Studio"});
  details.SetTrailer("trailer.mkv");

  auto* video = new CStreamDetailVideo();
  video->m_strCodec = "hevc";
  video->m_fAspect = 1.78f;
  video->m_iWidth = 1920;
  video->m_iHeight = 1080;
  video->m_iDuration = 1319;
  video->m_strStereoMode = "left_right";
  video->m_language = CLanguageTag::Parse("eng");
  video->m_strHdrType = "dolbyvision";
  video->m_strHdrDetail = "7MEL";
  video->SetSource(CStreamDetail::MEDIA);
  details.m_streamDetails.AddStream(video);
  AudioStreamInfo audioInfo;
  audioInfo.codecName = "dts";
  audioInfo.language = CLanguageTag::Parse("eng");
  audioInfo.channels = 6;
  audioInfo.flags = StreamFlags::FLAG_DEFAULT;
  details.m_streamDetails.AddStream(new CStreamDetailAudio(audioInfo, CStreamDetail::MEDIA));
  SubtitleStreamInfo subtitleInfo;
  subtitleInfo.language = CLanguageTag::Parse("ger");
  subtitleInfo.flags = StreamFlags::FLAG_FORCED;
  details.m_streamDetails.AddStream(new CStreamDetailSubtitle(subtitleInfo, CStreamDetail::MEDIA));
  details.m_streamDetails.DetermineBestStreams();

  for (const auto* name : {"Actor 1", "Actor 2"})
  {
    SActorInfo actor;
    actor.strName = name;
    actor.strRole = std::string{"Role of "} + name;
    actor.order = static_cast<int>(details.m_cast.size());
    actor.thumbUrl.ParseFromData(std::string{"<thumb>"} + name + ".jpg</thumb>");
    details.m_cast.emplace_back(std::move(actor));
  }
  details.SetArtist({"Artist"});
  details.SetShowLink({"Show link"});
  details.SetSeasons({{1, {"Season 1", "Season plot 1"}}});
  details.SetResumePoint(30.0, 1320.0, "<state><audio>2</audio></state>");
  details.m_dateAdded = CDateTime(2020, 1, 1, 10, 11, 12);
  details.SetOriginalLanguage("en");
  return details;
}

constexpr std::string_view POPULATED_TVSHOW{R"(<tvshow version="0">
  <title>Tom &amp; Jerry&apos;s &quot;Café&quot;</title>
  <originaltitle>Original title</originaltitle>
  <showtitle>Show title</showtitle>
  <sorttitle>Sort title</sorttitle>
  <ratings>
    <rating name="imdb" max="10" default="true">
      <value>7.500000</value>
      <votes>100</votes>
    </rating>
    <rating name="tmdb" max="10">
      <value>8.000000</value>
      <votes>50</votes>
    </rating>
  </ratings>
  <userrating>9</userrating>
  <episodebookmark>
    <position>60.000000</position>
    <total>120.000000</total>
    <playerstate>
      <state>
        <subtitle>1</subtitle>
      </state>
    </playerstate>
  </episodebookmark>
  <top250>12</top250>
  <season>2</season>
  <episode>3</episode>
  <displayseason>4</displayseason>
  <displayepisode>5</displayepisode>
  <outline>Outline</outline>
  <plot>Plot</plot>
  <tagline>Tagline</tagline>
  <runtime>22</runtime>
  <thumb aspect="poster" preview="p1.jpg">1.jpg</thumb>
  <thumb aspect="banner">2.jpg</thumb>
  <fanart url="http://f/">
    <thumb preview="p.jpg">f.jpg</thumb>
  </fanart>
  <mpaa>Rated R</mpaa>
  <playcount>2</playcount>
  <lastplayed>2020-01-02</lastplayed>
  <file>file.mkv</file>
  <path>/videos/</path>
  <filenameandpath>/videos/file.mkv</filenameandpath>
  <basepath>/videos/file.mkv</basepath>
  <episodeguide>
    <url cache="e.json">http://e/</url>
  </episodeguide>
  <id>tt0000001</id>
  <uniqueid type="imdb" default="true">tt0000001</uniqueid>
  <uniqueid type="tmdb">42</uniqueid>
  <genre>Drama</genre>
  <genre>Comedy</genre>
  <country>Germany</country>
  <set>
    <name>A set</name>
    <overview>Set overview</overview>
  </set>
  <tag>Tag</tag>
  <videoassettitle>Director&apos;s cut</videoassettitle>
  <videoassetid>40400</videoassetid>
  <videoassettype>1</videoassettype>
  <hasvideoversions>true</hasvideoversions>
  <hasvideoextras>false</hasvideoextras>
  <isdefaultvideoversion>true</isdefaultvideoversion>
  <credits>Writer</credits>
  <director>Director</director>
  <premiered>2001-02-03</premiered>
  <year>2001</year>
  <status>Ended</status>
  <code>P1</code>
  <aired>2001-02-04</aired>
  <studio>Studio</studio>
  <trailer>trailer.mkv</trailer>
  <fileinfo>
    <streamdetails>
      <video>
        <codec>hevc</codec>
        <aspect>1.780000</aspect>
        <width>1920</width>
        <height>1080</height>
        <durationinseconds>1319</durationinseconds>
        <stereomode>left_right</stereomode>
        <language>en</language>
        <hdrtype>dolbyvision</hdrtype>
        <hdrdetail>7MEL</hdrdetail>
      </video>
      <audio>
        <codec>dts</codec>
        <language>en</language>
        <channels>6</channels>
        <flags>
          <flag>default</flag>
        </flags>
      </audio>
      <subtitle>
        <language>de</language>
        <flags>
          <flag>forced</flag>
        </flags>
      </subtitle>
    </streamdetails>
  </fileinfo>
  <actor>
    <name>Actor 1</name>
    <role>Role of Actor 1</role>
    <order>0</order>
    <thumb>Actor 1.jpg</thumb>
  </actor>
  <actor>
    <name>Actor 2</name>
    <role>Role of Actor 2</role>
    <order>1</order>
    <thumb>Actor 2.jpg</thumb>
  </actor>
  <artist>Artist</artist>
  <showlink>Show link</showlink>
  <namedseason number="1">Season 1</namedseason>
  <seasonplot number="1">Season plot 1</seasonplot>
  <resume>
    <position>30.000000</position>
    <total>1320.000000</total>
    <playerstate>
      <state>
        <audio>2</audio>
      </state>
    </playerstate>
  </resume>
  <dateadded>2020-01-01 10:11:12</dateadded>
  <originallanguage>en</originallanguage>
  <art>
    <poster>poster.jpg</poster>
  </art>
</tvshow>)"};

std::string Normalized(std::string_view xml)
{
  CXBMCTinyXML2 doc;
  doc.Parse(xml);
  return XMLUtils::NodeStringSerialization(doc.RootElement(),
                                           XMLUtils::SerializationFormat::COMPACT);
}
} // namespace

TEST(TestVideoInfoTag, SavePopulated)
{
  CXBMCTinyXML2 artDoc;
  tinyxml2::XMLElement* art = artDoc.NewElement("art");
  XMLUtils::SetString(art, "poster", "poster.jpg");

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(PopulatedTag().Save(&doc, "tvshow", true, art));
  EXPECT_EQ(
      Normalized(POPULATED_TVSHOW),
      XMLUtils::NodeStringSerialization(doc.RootElement(), XMLUtils::SerializationFormat::COMPACT));
  // The caller keeps its node
  EXPECT_NE(nullptr, art->FirstChildElement("poster"));
}

TEST(TestVideoInfoTag, SaveTextEpisodeGuide)
{
  CVideoInfoTag details;
  details.SetEpisodeGuide(R"({"tmdb": "1234"})");

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(details.Save(&doc, "tvshow"));
  EXPECT_EQ(R"({"tmdb": "1234"})", XMLUtils::GetString(doc.RootElement(), "episodeguide"));
}

TEST(TestVideoInfoTag, NfoVersionZeroPreservesLoadAndRoundTrip)
{
  for (const std::string root : {"movie", "tvshow", "episodedetails", "musicvideo"})
  {
    SCOPED_TRACE(root);
    std::string unversionedExport;
    for (const std::string version : {"", " version=\"0\""})
    {
      SCOPED_TRACE(version);
      CXBMCTinyXML doc;
      doc.Parse("<" + root + version +
                "><title>Test title</title><plot>Test plot</plot>"
                "<id>tt1234567</id><year>2001</year><rating>7.5</rating><votes>123</votes></" +
                root + ">");

      CVideoInfoTag details;
      ASSERT_TRUE(details.Load(doc.RootElement(), true, false));
      EXPECT_EQ("Test title", details.m_strTitle);
      EXPECT_EQ("Test plot", details.m_strPlot);
      EXPECT_EQ("tt1234567", details.GetUniqueID());
      EXPECT_EQ(2001, details.GetYear());
      EXPECT_FLOAT_EQ(7.5f, details.GetRating().rating);
      EXPECT_EQ(123, details.GetRating().votes);

      CXBMCTinyXML2 saved;
      ASSERT_TRUE(details.Save(&saved, root));
      const std::string exported = XMLUtils::NodeStringSerialization(
          saved.RootElement(), XMLUtils::SerializationFormat::COMPACT);
      if (version.empty())
        unversionedExport = exported;
      else
        EXPECT_EQ(unversionedExport, exported);

      CVideoInfoTag reloaded;
      ASSERT_TRUE(LoadSaved(reloaded, saved));
      CXBMCTinyXML2 resaved;
      ASSERT_TRUE(reloaded.Save(&resaved, root));
      EXPECT_EQ(exported, XMLUtils::NodeStringSerialization(
                              resaved.RootElement(), XMLUtils::SerializationFormat::COMPACT));
    }
  }
}

TEST(TestVideoInfoTag, ReadTVShowSeasons)
{
  const std::string document =
      R"(<?xml version="1.0" encoding="UTF-8" standalone="yes" ?>
         <tvshow>
         <namedseason number="1">season 1</namedseason>
         <namedseason number="2"></namedseason>
         <namedseason number="3"></namedseason>
         <namedseason number="4">season 4</namedseason>
         <seasonplot number="3">plot 3</seasonplot>
         <seasonplot number="4">plot 4</seasonplot>
         <seasonplot number="5"></seasonplot>
         </tvshow>)";

  CXBMCTinyXML doc;
  doc.Parse(document, TIXML_ENCODING_UNKNOWN);

  CVideoInfoTag details;
  EXPECT_TRUE(details.Load(doc.RootElement(), true, false));

  const std::map<int, CVideoInfoTag::SeasonAttributes> reference = {
      {1, {"season 1", ""}}, {3, {"", "plot 3"}}, {4, {"season 4", "plot 4"}}};

  EXPECT_EQ(details.m_seasons, reference);
}

TEST(TestVideoInfoTag, ReadStreamDetailFlags)
{
  const std::string document =
      R"(<?xml version="1.0" encoding="UTF-8" standalone="yes" ?>
         <movie>
         <fileinfo>
         <streamdetails>
         <audio><codec>dts</codec><language>eng</language><channels>6</channels>
           <flags><flag>default</flag><flag>original</flag></flags></audio>
         <audio><codec>ac3</codec><language>fre</language><channels>2</channels></audio>
         <audio><codec>aac</codec><language>ger</language><channels>2</channels>
           <flags><flag>  Forced  </flag><flag>notaflag</flag><flag></flag></flags></audio>
         <subtitle><language>eng</language><flags><flag>forced</flag></flags></subtitle>
         <subtitle><language>fre</language></subtitle>
         <subtitle><language>ger</language><flags></flags></subtitle>
         </streamdetails>
         </fileinfo>
         </movie>)";

  CXBMCTinyXML doc;
  doc.Parse(document, TIXML_ENCODING_UNKNOWN);

  CVideoInfoTag details;
  EXPECT_TRUE(details.Load(doc.RootElement(), true, false));

  const CStreamDetails& streams = details.m_streamDetails;
  ASSERT_EQ(3, streams.GetAudioStreamCount());
  ASSERT_EQ(3, streams.GetSubtitleStreamCount());

  EXPECT_EQ(StreamFlags::FLAG_DEFAULT | StreamFlags::FLAG_ORIGINAL, streams.GetAudioFlags(1));
  EXPECT_EQ(StreamFlags::FLAG_FORCED, streams.GetSubtitleFlags(1));

  // An NFO written before flags existed has no <flags> element at all, which must
  // read back as no flags rather than leaving the field uninitialised.
  EXPECT_EQ(StreamFlags::FLAG_NONE, streams.GetAudioFlags(2));
  EXPECT_EQ(StreamFlags::FLAG_NONE, streams.GetSubtitleFlags(2));

  // Names are trimmed and case-insensitive; a name this build doesn't know, and an empty
  // one, are skipped rather than failing the whole stream.
  EXPECT_EQ(StreamFlags::FLAG_FORCED, streams.GetAudioFlags(3));

  // An empty <flags> block is a positive statement that the stream has no flags.
  EXPECT_EQ(StreamFlags::FLAG_NONE, streams.GetSubtitleFlags(3));
}

TEST(TestVideoInfoTag, ReadStreamDetailLanguageThatNamesNone)
{
  const std::string document =
      R"(<?xml version="1.0" encoding="UTF-8" standalone="yes" ?>
         <movie>
         <fileinfo>
         <streamdetails>
         <audio><codec>dts</codec><language> High Valyrian </language><channels>6</channels></audio>
         <subtitle><language>HIGH VALYRIAN</language></subtitle>
         </streamdetails>
         </fileinfo>
         </movie>)";

  CXBMCTinyXML doc;
  doc.Parse(document, TIXML_ENCODING_UNKNOWN);

  CVideoInfoTag details;
  EXPECT_TRUE(details.Load(doc.RootElement(), true, false));

  const CStreamDetails& streams = details.m_streamDetails;
  EXPECT_EQ(streams.GetAudioLanguage(1), CLanguageTag::Undetermined());
  EXPECT_EQ(streams.GetSubtitleLanguage(1), CLanguageTag::Undetermined());

  // Declared in <languagecodes>, it is a language, and its code is what the streamdetails table
  // holds and a smart playlist rule compares against
  KODI::LANGUAGE::I18N::CLanguageTable::GetInstance().Declare({{"hva", "High Valyrian"}});
  CVideoInfoTag declared;
  EXPECT_TRUE(declared.Load(doc.RootElement(), true, false));
  EXPECT_EQ(declared.m_streamDetails.GetAudioLanguage(1).ToString(), "hva");
  EXPECT_EQ(declared.m_streamDetails.GetSubtitleLanguage(1).ToString(), "hva");
  KODI::LANGUAGE::I18N::CLanguageTable::GetInstance().Reset();
}

TEST(TestVideoInfoTag, WriteStreamDetailFlags)
{
  // Flags survive an export/import cycle, so a library rebuilt from exported NFOs
  // keeps them.
  AudioStreamInfo audioInfo;
  audioInfo.codecName = "dts";
  audioInfo.language = CLanguageTag::Parse("eng");
  audioInfo.channels = 6;
  audioInfo.flags =
      static_cast<StreamFlags>(StreamFlags::FLAG_DEFAULT | StreamFlags::FLAG_ORIGINAL);

  SubtitleStreamInfo subtitleInfo;
  subtitleInfo.language = CLanguageTag::Parse("eng");
  subtitleInfo.flags = StreamFlags::FLAG_FORCED;

  CVideoInfoTag details;
  details.m_streamDetails.AddStream(new CStreamDetailAudio(audioInfo, CStreamDetail::MEDIA));
  details.m_streamDetails.AddStream(new CStreamDetailSubtitle(subtitleInfo, CStreamDetail::MEDIA));
  details.m_streamDetails.DetermineBestStreams();

  CXBMCTinyXML2 xmlDoc;
  ASSERT_TRUE(details.Save(&xmlDoc, "movie"));

  CVideoInfoTag reloaded;
  ASSERT_TRUE(LoadSaved(reloaded, xmlDoc));

  EXPECT_EQ(audioInfo.flags, reloaded.m_streamDetails.GetAudioFlags(1));
  EXPECT_EQ(subtitleInfo.flags, reloaded.m_streamDetails.GetSubtitleFlags(1));
}

TEST(TestVideoInfoTag, SaveRuntime)
{
  CVideoInfoTag details;
  details.SetDuration(1320);
  auto* video = new CStreamDetailVideo();
  video->m_iDuration = 1319;
  video->SetSource(CStreamDetail::MEDIA);
  details.m_streamDetails.AddStream(video);
  details.m_streamDetails.DetermineBestStreams();

  CXBMCTinyXML2 xmlDoc;
  ASSERT_TRUE(details.Save(&xmlDoc, "episodedetails"));
  int runtime{0};
  EXPECT_TRUE(XMLUtils::GetInt(xmlDoc.RootElement(), "runtime", runtime));
  EXPECT_EQ(22, runtime);

  CVideoInfoTag reloaded;
  ASSERT_TRUE(LoadSaved(reloaded, xmlDoc));
  EXPECT_EQ(1320u, reloaded.GetStaticDuration());

  CVideoInfoTag noRuntime;
  CXBMCTinyXML2 noRuntimeDoc;
  ASSERT_TRUE(noRuntime.Save(&noRuntimeDoc, "episodedetails"));
  EXPECT_EQ(nullptr, noRuntimeDoc.RootElement()->FirstChildElement("runtime"));
}

TEST(TestVideoInfoTag, WriteVideoStreamDetails)
{
  auto* video = new CStreamDetailVideo();
  video->m_strCodec = "hevc";
  video->m_language = CLanguageTag::Parse("eng");
  video->m_strHdrType = "dolbyvision";
  video->m_strHdrDetail = "7MEL";
  video->SetSource(CStreamDetail::MEDIA);

  CVideoInfoTag details;
  details.m_streamDetails.AddStream(video);
  details.m_streamDetails.DetermineBestStreams();

  CXBMCTinyXML2 xmlDoc;
  ASSERT_TRUE(details.Save(&xmlDoc, "movie"));

  CVideoInfoTag reloaded;
  ASSERT_TRUE(LoadSaved(reloaded, xmlDoc));

  EXPECT_EQ("eng", reloaded.m_streamDetails.GetVideoLanguage(1).AsIso6392B());
  EXPECT_EQ("7MEL", reloaded.m_streamDetails.GetVideoHdrDetail(1));
}

TEST(TestVideoInfoTag, WriteStreamLanguagesAsTheirWholeTag)
{
  auto* video = new CStreamDetailVideo();
  video->m_language = CLanguageTag::Parse("en-AU");
  video->SetSource(CStreamDetail::MEDIA);
  auto* audio = new CStreamDetailAudio();
  audio->m_language = CLanguageTag::Parse("pob");
  audio->SetSource(CStreamDetail::MEDIA);
  auto* subtitle = new CStreamDetailSubtitle();
  subtitle->m_language = CLanguageTag::Parse("zh-Hant");
  subtitle->SetSource(CStreamDetail::MEDIA);

  CVideoInfoTag details;
  details.m_streamDetails.AddStream(video);
  details.m_streamDetails.AddStream(audio);
  details.m_streamDetails.AddStream(subtitle);
  details.m_streamDetails.DetermineBestStreams();

  CXBMCTinyXML2 xmlDoc;
  ASSERT_TRUE(details.Save(&xmlDoc, "movie"));

  const tinyxml2::XMLElement* streams{
      xmlDoc.RootElement()->FirstChildElement("fileinfo")->FirstChildElement("streamdetails")};
  EXPECT_STREQ("en-AU",
               streams->FirstChildElement("video")->FirstChildElement("language")->GetText());
  EXPECT_STREQ("pt-BR",
               streams->FirstChildElement("audio")->FirstChildElement("language")->GetText());
  EXPECT_STREQ("zh-Hant",
               streams->FirstChildElement("subtitle")->FirstChildElement("language")->GetText());
}

TEST(TestVideoInfoTag, EpisodeBookmarkAbsentIsNotExported)
{
  for (const std::string xml :
       {"<episodedetails/>", "<episodedetails><episodebookmark/></episodedetails>",
        "<episodedetails><episodebookmark><playerstate><libbluraystate version=\"1\">"
        "<playlistId>800</playlistId></libbluraystate></playerstate>"
        "</episodebookmark></episodedetails>",
        "<episodedetails><epbookmark>0.000000</epbookmark></episodedetails>"})
  {
    SCOPED_TRACE(xml);
    CXBMCTinyXML source;
    source.Parse(xml);
    CVideoInfoTag details;
    ASSERT_TRUE(details.Load(source.RootElement()));
    EXPECT_FALSE(details.HasEpisodeBookmark());
    CXBMCTinyXML2 saved;
    ASSERT_TRUE(details.Save(&saved, "episodedetails"));
    EXPECT_EQ(nullptr, saved.RootElement()->FirstChildElement("episodebookmark"));
  }
}

TEST(TestVideoInfoTag, EpisodeBookmarkZeroRoundTripsWithPlayerState)
{
  for (const std::string time : {"0", "12.5"})
  {
    SCOPED_TRACE(time);
    const std::string state =
        "<libbluraystate version=\"1\"><playlistId>800</playlistId></libbluraystate>";
    CXBMCTinyXML source;
    source.Parse("<episodedetails><episodebookmark><position>" + time + "</position><playerstate>" +
                 state + "</playerstate></episodebookmark></episodedetails>");
    CVideoInfoTag details;
    ASSERT_TRUE(details.Load(source.RootElement()));
    ASSERT_TRUE(details.HasEpisodeBookmark());
    EXPECT_EQ(CBookmark::EPISODE, details.m_EpBookmark.type);
    // NFO bookmarks need no total duration to be valid or mergeable.
    EXPECT_DOUBLE_EQ(0.0, details.m_EpBookmark.totalTimeInSeconds);
    EXPECT_EQ(state, details.m_EpBookmark.playerState);

    CXBMCTinyXML2 saved;
    ASSERT_TRUE(details.Save(&saved, "episodedetails"));
    ASSERT_NE(nullptr, saved.RootElement()->FirstChildElement("episodebookmark"));
    CVideoInfoTag reloaded;
    ASSERT_TRUE(LoadSaved(reloaded, saved));
    ASSERT_TRUE(reloaded.HasEpisodeBookmark());
    EXPECT_DOUBLE_EQ(std::stod(time), reloaded.m_EpBookmark.timeInSeconds);
    EXPECT_EQ(state, reloaded.m_EpBookmark.playerState);
  }
}

TEST(TestVideoInfoTag, EpisodeBookmarkZeroWithoutPlayerState)
{
  for (const std::string position : {"0", " 0 ", "+0"})
  {
    SCOPED_TRACE(position);
    CXBMCTinyXML source;
    source.Parse("<episodedetails><episodebookmark><position>" + position +
                 "</position></episodebookmark></episodedetails>");
    CVideoInfoTag details;
    ASSERT_TRUE(details.Load(source.RootElement()));
    EXPECT_TRUE(details.HasEpisodeBookmark());
    EXPECT_DOUBLE_EQ(0.0, details.m_EpBookmark.timeInSeconds);
    CXBMCTinyXML2 saved;
    ASSERT_TRUE(details.Save(&saved, "episodedetails"));
    EXPECT_NE(nullptr, saved.RootElement()->FirstChildElement("episodebookmark"));
  }
}

TEST(TestVideoInfoTag, EpisodeBookmarkRejectsInvalidPosition)
{
  for (const std::string time : {"", " ", "garbage", "12oops", "-1", "nan", "inf", "1e9999"})
  {
    for (const bool legacy : {false, true})
    {
      SCOPED_TRACE(time);
      SCOPED_TRACE(legacy);
      const std::string bookmark =
          legacy ? "<epbookmark>" + time + "</epbookmark>"
                 : "<episodebookmark><position>" + time + "</position></episodebookmark>";
      CXBMCTinyXML source;
      source.Parse("<episodedetails>" + bookmark + "</episodedetails>");
      CVideoInfoTag details;
      ASSERT_TRUE(details.Load(source.RootElement()));
      EXPECT_FALSE(details.HasEpisodeBookmark());
      CXBMCTinyXML2 saved;
      ASSERT_TRUE(details.Save(&saved, "episodedetails"));
      EXPECT_EQ(nullptr, saved.RootElement()->FirstChildElement("episodebookmark"));
    }
  }
}

TEST(TestVideoInfoTag, EpisodeBookmarkMergePreservesZeroWithoutDuration)
{
  CVideoInfoTag existing;
  existing.m_EpBookmark.timeInSeconds = 42.0;
  CVideoInfoTag replacement;
  replacement.m_EpBookmark.timeInSeconds = 0.0;
  replacement.m_EpBookmark.playerState =
      "<libbluraystate version=\"1\"><playlistId>800</playlistId></libbluraystate>";
  existing.Merge(replacement);
  EXPECT_TRUE(existing.HasEpisodeBookmark());
  EXPECT_DOUBLE_EQ(0.0, existing.m_EpBookmark.timeInSeconds);
  EXPECT_EQ(replacement.m_EpBookmark.playerState, existing.m_EpBookmark.playerState);

  CVideoInfoTag absent;
  existing.Merge(absent);
  EXPECT_TRUE(existing.HasEpisodeBookmark());
  EXPECT_DOUBLE_EQ(0.0, existing.m_EpBookmark.timeInSeconds);
  EXPECT_EQ(replacement.m_EpBookmark.playerState, existing.m_EpBookmark.playerState);
}

TEST(TestVideoInfoTag, EpisodeBookmarkRoundTrip)
{
  CVideoInfoTag details;
  details.m_EpBookmark.timeInSeconds = 5479.0;
  details.m_EpBookmark.totalTimeInSeconds = 16066.5;

  CXBMCTinyXML2 xmlDoc;
  ASSERT_TRUE(details.Save(&xmlDoc, "episodedetails"));

  CVideoInfoTag reloaded;
  ASSERT_TRUE(LoadSaved(reloaded, xmlDoc));

  EXPECT_DOUBLE_EQ(5479.0, reloaded.m_EpBookmark.timeInSeconds);
  EXPECT_DOUBLE_EQ(16066.5, reloaded.m_EpBookmark.totalTimeInSeconds);
}

namespace
{
class TestVideoInfoTagArchive : public testing::Test
{
protected:
  TestVideoInfoTagArchive() : m_file(XBMC_CREATETEMPFILE(".ar")) {}
  ~TestVideoInfoTagArchive() override { EXPECT_TRUE(XBMC_DELETETEMPFILE(m_file)); }

  CVideoInfoTag StoredAndLoaded(CVideoInfoTag details)
  {
    CArchive store(m_file, CArchive::store);
    details.Archive(store);
    store.Close();

    EXPECT_EQ(0, m_file->Seek(0, SEEK_SET));
    CVideoInfoTag loaded;
    CArchive load(m_file, CArchive::load);
    loaded.Archive(load);
    load.Close();
    return loaded;
  }

  XFILE::CFile* m_file;
};
} // unnamed namespace

TEST_F(TestVideoInfoTagArchive, AnAbsentEpisodeBookmarkStaysAbsent)
{
  ASSERT_NE(nullptr, m_file);
  EXPECT_FALSE(StoredAndLoaded(CVideoInfoTag{}).HasEpisodeBookmark());
}

TEST_F(TestVideoInfoTagArchive, EpisodeBookmarkAtZeroRetainsPlayerState)
{
  ASSERT_NE(nullptr, m_file);
  CVideoInfoTag details;
  details.m_EpBookmark.timeInSeconds = 0.0;
  details.m_EpBookmark.playerState =
      "<libbluraystate version=\"1\"><playlistId>800</playlistId></libbluraystate>";
  const CVideoInfoTag loaded{StoredAndLoaded(details)};
  EXPECT_TRUE(loaded.HasEpisodeBookmark());
  EXPECT_DOUBLE_EQ(0.0, loaded.m_EpBookmark.timeInSeconds);
  EXPECT_EQ(details.m_EpBookmark.playerState, loaded.m_EpBookmark.playerState);
}

TEST_F(TestVideoInfoTagArchive, AnUnsetPlayCountStaysUnset)
{
  ASSERT_NE(nullptr, m_file);
  EXPECT_FALSE(StoredAndLoaded(CVideoInfoTag{}).IsPlayCountSet());
}

TEST_F(TestVideoInfoTagArchive, APlayCountOfZeroStaysSet)
{
  ASSERT_NE(nullptr, m_file);
  CVideoInfoTag details;
  details.SetPlayCount(0);
  const CVideoInfoTag loaded{StoredAndLoaded(details)};
  EXPECT_TRUE(loaded.IsPlayCountSet());
  EXPECT_EQ(0, loaded.GetPlayCount());
}

TEST(TestVideoInfoTag, ReadTextEpisodeGuide)
{
  CXBMCTinyXML doc;
  doc.Parse(std::string{
      "<tvshow><episodeguide>{&quot;tmdb&quot;: &quot;1234&quot;}</episodeguide></tvshow>"});

  CVideoInfoTag details;
  ASSERT_TRUE(details.Load(doc.RootElement(), true, false));
  EXPECT_EQ(R"(<episodeguide>{"tmdb": "1234"}</episodeguide>)", details.m_strEpisodeGuide);

  CXBMCTinyXML2 saved;
  ASSERT_TRUE(details.Save(&saved, "tvshow"));
  CVideoInfoTag reloaded;
  ASSERT_TRUE(LoadSaved(reloaded, saved));
  EXPECT_EQ(details.m_strEpisodeGuide, reloaded.m_strEpisodeGuide);
}

// Trick to make protected methods accessible for testing
class CVideoInfoTagTest : public CVideoInfoTag
{
public:
  bool ForwardSaveTvShowSeasons(tinyxml2::XMLNode* node) { return SaveTvShowSeasons(node); }
};

TEST(TestVideoInfoTag, SaveTVShowSeasons)
{
  const std::map<int, CVideoInfoTag::SeasonAttributes> reference = {
      {1, {"season 1", "plot 1"}}, {2, {"", "plot 2"}}, {3, {"season 3", ""}}, {4, {"", ""}}};

  const std::string referenceXml = R"(<namedseason number="1">season 1</namedseason>)"
                                   R"(<seasonplot number="1">plot 1</seasonplot>)"
                                   R"(<seasonplot number="2">plot 2</seasonplot>)"
                                   R"(<namedseason number="3">season 3</namedseason>)";

  CVideoInfoTagTest details;
  details.SetSeasons(reference);

  CXBMCTinyXML2 xmlDoc;
  details.ForwardSaveTvShowSeasons(&xmlDoc);

  EXPECT_EQ(referenceXml, XMLUtils::NodeStringSerialization(
                              xmlDoc.RootElement(), XMLUtils::SerializationFormat::COMPACT));
}

TEST(TestVideoInfoTag, SetUniqueIDs)
{
  // initial state: no default, empty list.
  CVideoInfoTag details;
  std::map<std::string, std::string, std::less<>> reference = {};

  EXPECT_EQ(details.GetDefaultUniqueID(), "unknown");
  EXPECT_EQ(details.GetUniqueIDs(), reference);

  // usual flow: initialize from initial state with a list.
  // entries with blank type or uniqueid are ignored
  std::map<std::string, std::string, std::less<>> test = {
      {"imdb", "tt4577466"}, {"tmdb", "64043"}, {"tvdb", "299350"}, {"", "123456"}, {"foo", ""}};
  reference = {{"imdb", "tt4577466"}, {"tmdb", "64043"}, {"tvdb", "299350"}};

  details.SetUniqueIDs(test);
  details.SetUniqueID("64043", "tmdb", true);

  EXPECT_EQ(details.GetDefaultUniqueID(), "tmdb");
  EXPECT_EQ(details.GetUniqueIDs(), reference);

  // current update behavior, not sure why:
  // the former default type and value from the previous list of uniqueids are added back when
  // omitted from the new list - instead of reverting to "unknown" default and setting the list as provided.
  test = {{"imdb", "tt4577466"}, {"tvdb", "299350"}};
  details.SetUniqueIDs(test);

  EXPECT_EQ(details.GetDefaultUniqueID(), "tmdb");
  EXPECT_EQ(details.GetUniqueIDs(), reference);

  // setting a blank list clears all except the previous default
  test = {};
  reference = {{"tmdb", "64043"}};
  details.SetUniqueIDs(test);

  EXPECT_EQ(details.GetDefaultUniqueID(), "tmdb");
  EXPECT_EQ(details.GetUniqueIDs(), reference);

  // except when there is no explicit default, then setting a blank list clears the list.
  CVideoInfoTag details2;
  details2.SetUniqueIDs(reference);
  details2.SetUniqueIDs(test);

  EXPECT_EQ(details2.GetDefaultUniqueID(), "unknown");
  EXPECT_EQ(details2.GetUniqueIDs(), test);
}

struct TestOriginalLanguage
{
  std::string input;
  std::string expected;
  bool status = true;
};

std::ostream& operator<<(std::ostream& os, const TestOriginalLanguage& rhs)
{
  return os << rhs.input;
}

// clang-format off
const TestOriginalLanguage OriginalLanguageTests[] = {
    {"en", "en"}, // ISO 639-1
    {"eng", "en"}, // ISO 639-2
    {"fra", "fr"}, // ISO 639-2/T
    {"fre", "fr"}, // ISO 639-2/B
    {"en-US", "en-US"}, // BCP 47 lang-region
    {"zh-guoyu", "zh-guoyu"}, // Grandfathered BCP 47
    // Future: expected to be rewritten to the preferred language defined in the registry
    // Other tests for canonicalization will be needed as well
    {"english", "en"}, // English name
    {"foobarbaz", "", false}, // Unknown English name
    {"", ""}, // Clears it
};
// clang-format on

class OriginalLanguageTester : public testing::Test,
                               public testing::WithParamInterface<TestOriginalLanguage>
{
};

TEST_P(OriginalLanguageTester, SetOriginalLanguage)
{
  auto& param = GetParam();

  CVideoInfoTag tag;
  bool status = tag.SetOriginalLanguage(param.input);
  EXPECT_EQ(param.status, status);
  if (status)
  {
    // { required to quiet clang warning about dangling else
    EXPECT_EQ(param.expected, tag.GetOriginalLanguage().ToString());
  }
}

INSTANTIATE_TEST_SUITE_P(TestVideoInfoTag,
                         OriginalLanguageTester,
                         testing::ValuesIn(OriginalLanguageTests));

// Sorting a list by an audio field must order it by the stream the list displays, which is the
// stream playback will start with, not by the technically best stream that is not shown.
class AudioSortKeyTester : public testing::Test
{
protected:
  void SetUp() override
  {
    m_settingOriginal = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
        CSettings::SETTING_LOCALE_AUDIOLANGUAGE);
    m_languageOriginal = KODI::LANGUAGE::CLanguage::GetInstance();
    m_languageDetailsOriginal = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
        CSettings::SETTING_VIDEOLIBRARY_LANGUAGEDETAILS);
  }

  void TearDown() override
  {
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
        CSettings::SETTING_LOCALE_AUDIOLANGUAGE, m_settingOriginal);
    KODI::LANGUAGE::CLanguage::GetInstance() = m_languageOriginal;
    DescribeStream(m_languageDetailsOriginal);
  }

  static void DescribeStream(int languageDetails)
  {
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
        CSettings::SETTING_VIDEOLIBRARY_LANGUAGEDETAILS, languageDetails);
  }

  static void PreferLanguage(const std::string& language)
  {
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
        CSettings::SETTING_LOCALE_AUDIOLANGUAGE, language);
    KODI::LANGUAGE::CLanguage::GetInstance().SetAudio(language);
  }

  // A German TrueHD 7.1 track that outranks an English AC3 5.1 one on quality alone
  static CVideoInfoTag MakeTagWithTwoAudioStreams()
  {
    CVideoInfoTag tag;
    for (const auto& [language, codec, channels] :
         {std::tuple{"ger", "truehd", 8}, std::tuple{"eng", "ac3", 6}})
    {
      auto* audio = new CStreamDetailAudio();
      audio->m_language = CLanguageTag::Parse(language);
      audio->m_strCodec = codec;
      audio->m_iChannels = channels;
      audio->SetSource(CStreamDetail::MEDIA);
      tag.m_streamDetails.AddStream(audio);
    }
    tag.m_streamDetails.DetermineBestStreams();
    return tag;
  }

  // Three tracks that give each setting a different answer: the disc nominates the French one,
  // the German one is technically the best, and an English speaker would hear the English one.
  static CVideoInfoTag MakeTagWhereEverySettingDiffers()
  {
    CVideoInfoTag tag;
    for (const auto& [language, codec, channels, flags] :
         {std::tuple{"ger", "truehd", 8, StreamFlags::FLAG_NONE},
          std::tuple{"fra", "ac3", 2, StreamFlags::FLAG_DEFAULT},
          std::tuple{"eng", "dts", 6, StreamFlags::FLAG_NONE}})
    {
      auto* audio = new CStreamDetailAudio();
      audio->m_language = KODI::LANGUAGE::CLanguageTag::Parse(language);
      audio->m_strCodec = codec;
      audio->m_iChannels = channels;
      audio->m_flags = flags;
      audio->SetSource(CStreamDetail::MEDIA);
      tag.m_streamDetails.AddStream(audio);
    }
    tag.m_streamDetails.DetermineBestStreams();
    return tag;
  }

  std::string m_settingOriginal;
  KODI::LANGUAGE::CLanguage m_languageOriginal;
  int m_languageDetailsOriginal{CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_PLAYER};
};

TEST_F(AudioSortKeyTester, OrdersByThePreferredLanguageStream)
{
  const CVideoInfoTag tag{MakeTagWithTwoAudioStreams()};

  // The technically best stream is the German one, so that is what the sort key used to be
  ASSERT_EQ("truehd", tag.m_streamDetails.GetAudioCodec());

  PreferLanguage("eng");

  SortItem sortable;
  tag.ToSortable(sortable, Field::AUDIO_CODEC);
  EXPECT_EQ("ac3", sortable[Field::AUDIO_CODEC].asString());

  tag.ToSortable(sortable, Field::AUDIO_CHANNELS);
  EXPECT_EQ(6, sortable[Field::AUDIO_CHANNELS].asInteger());

  tag.ToSortable(sortable, Field::AUDIO_LANGUAGE);
  EXPECT_EQ("en", sortable[Field::AUDIO_LANGUAGE].asString());
}

TEST_F(AudioSortKeyTester, FallsBackToTheBestStreamWithoutALanguagePreference)
{
  const CVideoInfoTag tag{MakeTagWithTwoAudioStreams()};

  PreferLanguage("mediadefault");

  SortItem sortable;
  tag.ToSortable(sortable, Field::AUDIO_CODEC);
  EXPECT_EQ("truehd", sortable[Field::AUDIO_CODEC].asString());
}

TEST_F(AudioSortKeyTester, DescribedStreamFollowsTheLanguageDetailsSetting)
{
  // Each option names a different one of the three tracks, so a wrong reading of the setting
  // cannot pass by coincidence.
  const CVideoInfoTag tag{MakeTagWhereEverySettingDiffers()};
  PreferLanguage("eng");

  DescribeStream(CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_PLAYER);
  EXPECT_EQ("eng",
            tag.m_streamDetails.GetAudioLanguage(tag.GetDescribedAudioStreamIndex()).AsIso6392B());

  DescribeStream(CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_DEFAULT);
  EXPECT_EQ("fre",
            tag.m_streamDetails.GetAudioLanguage(tag.GetDescribedAudioStreamIndex()).AsIso6392B());

  DescribeStream(CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_BEST);
  EXPECT_EQ("ger",
            tag.m_streamDetails.GetAudioLanguage(tag.GetDescribedAudioStreamIndex()).AsIso6392B());
}

TEST_F(AudioSortKeyTester, DefaultFallsBackToTheBestStreamWhenNothingIsNominated)
{
  // Neither track carries the default flag, so "Default" has nothing to name and the best
  // stream is the only answer left.
  const CVideoInfoTag tag{MakeTagWithTwoAudioStreams()};
  PreferLanguage("eng");

  DescribeStream(CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_DEFAULT);
  EXPECT_EQ("ger",
            tag.m_streamDetails.GetAudioLanguage(tag.GetDescribedAudioStreamIndex()).AsIso6392B());
}

TEST_F(AudioSortKeyTester, SortKeyFollowsTheLanguageDetailsSetting)
{
  // The sort key has to move with the label, or a list orders on a value it does not show.
  const CVideoInfoTag tag{MakeTagWhereEverySettingDiffers()};
  PreferLanguage("eng");
  SortItem sortable;

  DescribeStream(CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_DEFAULT);
  tag.ToSortable(sortable, Field::AUDIO_CODEC);
  EXPECT_EQ("ac3", sortable[Field::AUDIO_CODEC].asString());
  tag.ToSortable(sortable, Field::AUDIO_CHANNELS);
  EXPECT_EQ(2, sortable[Field::AUDIO_CHANNELS].asInteger());

  DescribeStream(CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_BEST);
  tag.ToSortable(sortable, Field::AUDIO_LANGUAGE);
  EXPECT_EQ("de", sortable[Field::AUDIO_LANGUAGE].asString());
}

//! Content geometry survives the export and import round trip, as the ratios alone.
TEST(TestVideoInfoTag, ContentGeometryRoundTripsThroughNfo)
{
  using namespace KODI::VIDEO::GEOMETRY;

  CVideoInfoTag written;
  written.m_contentGeometry.Set(
      {.aspects = {2.35f, 1.78f}, .identity = FileIdentity{68'719'476'736, 1'700'000'000}});
  ASSERT_TRUE(written.HasContentGeometry());

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(written.Save(&doc, "movie", true));

  const tinyxml2::XMLElement* block{doc.RootElement()->FirstChildElement("contentgeometry")};
  ASSERT_NE(nullptr, block);

  // Only what describes the picture is written: each ratio, human readable, dominant first.
  std::vector<std::string> written_;
  for (const tinyxml2::XMLElement* child = block->FirstChildElement(); child;
       child = child->NextSiblingElement())
  {
    EXPECT_STREQ("aspect", child->Value());
    written_.emplace_back(child->GetText() ? child->GetText() : "");
  }
  EXPECT_EQ((std::vector<std::string>{"2.35", "1.78"}), written_);

  CVideoInfoTag read;
  ASSERT_TRUE(LoadSaved(read, doc));

  ASSERT_TRUE(read.HasContentGeometry());
  const ContentGeometryRecord loaded{read.m_contentGeometry.Get()};
  EXPECT_EQ(written.m_contentGeometry.Get().aspects, loaded.aspects);
  EXPECT_TRUE(loaded.Varies());
  EXPECT_EQ(CONTENT_GEOMETRY_ALGORITHM_VERSION, loaded.algorithmVersion);

  // The file an NFO describes is identified when the record is stored, not from the NFO.
  EXPECT_FALSE(loaded.identity.IsKnown());
}

//! A record that found nothing has nothing to tell an NFO.
TEST(TestVideoInfoTag, NoReadingWritesNoContentGeometry)
{
  CVideoInfoTag written;
  written.m_contentGeometry.Set({.aspects = {}, .identity = {8'000'000'000, 1'700'000'000}});

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(written.Save(&doc, "movie", true));

  EXPECT_EQ(nullptr, doc.RootElement()->FirstChildElement("contentgeometry"));
}

//! An NFO with no geometry leaves the tag reporting none, not an empty rectangle.
TEST(TestVideoInfoTag, AnNfoWithoutContentGeometryHasNone)
{
  const std::string document{R"(<movie><title>No geometry here</title></movie>)"};

  CXBMCTinyXML doc;
  doc.Parse(document, TIXML_ENCODING_UNKNOWN);

  CVideoInfoTag details;
  ASSERT_TRUE(details.Load(doc.RootElement(), true, false));
  EXPECT_FALSE(details.HasContentGeometry());
}

/*!
 * The archive is how a tag reaches the GUI's cache and a plugin's item, and it carries the
 * content geometry field by field - so a mismatched pair of operators silently corrupts every
 * field after it rather than failing.
 */
TEST(TestVideoInfoTag, ContentGeometryRoundTripsThroughTheArchive)
{
  using namespace KODI::VIDEO::GEOMETRY;

  CVideoInfoTag written;
  written.m_strTitle = "archived";

  // Not the current version, so that losing this field is visible here rather than only in
  // whatever later reports the record as fresh when it is stale.
  const ContentGeometryRecord record{.aspects = {2.35f, 1.78f},
                                     .algorithmVersion = CONTENT_GEOMETRY_ALGORITHM_VERSION - 1,
                                     .identity = FileIdentity{68'719'476'736, 1'700'000'000}};
  written.m_contentGeometry.Set(record);

  // A field written after the geometry, which is what a mismatched pair damages first.
  written.m_showLink = {"a show", "another"};

  XFILE::CFile* const file{XBMC_CREATETEMPFILE(".ar")};
  ASSERT_NE(nullptr, file);

  CArchive out(file, CArchive::store);
  written.Archive(out);
  out.Close();

  ASSERT_EQ(0, file->Seek(0, SEEK_SET));

  CVideoInfoTag read;
  CArchive in(file, CArchive::load);
  read.Archive(in);
  in.Close();

  const ContentGeometryRecord loaded{read.m_contentGeometry.Get()};
  EXPECT_EQ(record.aspects, loaded.aspects);
  EXPECT_EQ(record.algorithmVersion, loaded.algorithmVersion);
  EXPECT_EQ(record.identity.size, loaded.identity.size);
  EXPECT_EQ(record.identity.time, loaded.identity.time);
  EXPECT_EQ(written.m_showLink, read.m_showLink) << "the operators are out of step";

  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}

/*!
 * The library's answer: what every listing row, every VideoLibrary.Get*Details response and
 * every skin label is resolved through. Its stated contract is that it agrees with what the
 * player publishes for the same file.
 */
TEST(TestVideoInfoTag, AnUnmeasuredTagResolvesToNothingRatherThanItsFrame)
{
  CVideoInfoTag tag;
  ASSERT_FALSE(tag.HasContentGeometry());

  const KODI::VIDEO::GEOMETRY::EffectiveGeometry resolved{tag.ResolveContentGeometry()};

  // Not the coded frame: the library has no stream to ask, and publishing the frame's own
  // ratio would say the content had been established when nothing was measured.
  EXPECT_EQ(KODI::VIDEO::GEOMETRY::GeometrySource::Container, resolved.source);
  EXPECT_TRUE(KODI::VIDEO::GEOMETRY::ContentAspectsOf(resolved).aspects.empty());
}

namespace
{
//! \brief A tag for an HD file, measured as \p aspects.
CVideoInfoTag MeasuredTag(std::vector<float> aspects = {2.40f})
{
  VideoStreamInfo info;
  info.width = 1920;
  info.height = 1080;
  info.videoAspectRatio = 16.0f / 9.0f;

  CVideoInfoTag tag;
  tag.m_streamDetails.AddStream(new CStreamDetailVideo(info, 0, CStreamDetail::MEDIA));
  tag.m_streamDetails.DetermineBestStreams();
  tag.m_contentGeometry.Set({.aspects = std::move(aspects), .identity = {}});
  return tag;
}
} // unnamed namespace

TEST(TestVideoInfoTag, AMeasuredTagResolvesToTheRatioItWasMeasuredAt)
{
  using namespace KODI::VIDEO::GEOMETRY;

  const EffectiveGeometry resolved{MeasuredTag().ResolveContentGeometry()};

  EXPECT_EQ(GeometrySource::Cached, resolved.source);
  EXPECT_EQ("2.40", resolved.label);
  EXPECT_FALSE(resolved.stale);
  TEST::ExpectRect(resolved.displayRect, 0.0f, 140.0f, 1920.0f, 940.0f);
}

//! A record from a superseded detector keeps serving, and says it is stale rather than
//! withholding a rectangle a mask is already sitting at.
TEST(TestVideoInfoTag, AStaleRecordIsStillResolvedAndSaysSo)
{
  using namespace KODI::VIDEO::GEOMETRY;

  CVideoInfoTag tag{MeasuredTag()};
  ContentGeometryRecord record{tag.m_contentGeometry.Get()};
  record.algorithmVersion = CONTENT_GEOMETRY_ALGORITHM_VERSION - 1;
  tag.m_contentGeometry.Set(std::move(record));

  const EffectiveGeometry resolved{tag.ResolveContentGeometry()};

  EXPECT_EQ(GeometrySource::Cached, resolved.source);
  EXPECT_TRUE(resolved.stale);
  EXPECT_EQ("2.40", resolved.label);
}

/*!
 * The stored ratios reach the answer, which is what makes a title reporting more than one ratio
 * possible from a listing at all.
 */
TEST(TestVideoInfoTag, TheStoredRatiosReachTheResolvedSections)
{
  using namespace KODI::VIDEO::GEOMETRY;

  const EffectiveGeometry resolved{MeasuredTag({2.40f, 1.78f}).ResolveContentGeometry()};

  ASSERT_EQ(2u, resolved.sections.size());
  EXPECT_EQ("2.40", resolved.sections[0].label);
  EXPECT_EQ("1.78", resolved.sections[1].label);

  const ContentAspectSet aspects{ContentAspectsOf(resolved)};
  EXPECT_TRUE(aspects.varies);
  ASSERT_EQ(2u, aspects.aspects.size());
}

//! The frame a ratio is fitted into comes from the stream details, so a tag without them has
//! nowhere to place it.
TEST(TestVideoInfoTag, ATagWithoutAVideoStreamResolvesToNothing)
{
  CVideoInfoTag tag;
  tag.m_contentGeometry.Set({.aspects = {2.40f}, .identity = {}});

  EXPECT_EQ(KODI::VIDEO::GEOMETRY::GeometrySource::Container, tag.ResolveContentGeometry().source);
}

/*!
 * The agreement the contract rests on. The library resolves the stored record against the
 * stream details; the player resolves the same record against the stream it is playing. Given
 * the same measurement they must name the same ratio, or a title reads one way in a list and
 * another while it plays.
 */
TEST(TestVideoInfoTag, TheLibraryAndThePlayerNameTheSameRatio)
{
  using namespace KODI::VIDEO::GEOMETRY;

  const CVideoInfoTag tag{MeasuredTag()};
  const EffectiveGeometry library{tag.ResolveContentGeometry()};

  GeometryInputs player;
  player.stream.coded = CRectInt{0, 0, 1920, 1080};
  player.stream.displayAspect = 16.0f / 9.0f;
  player.cached.state = ContentGeometryState::VALID;
  player.cached.record = tag.m_contentGeometry.Get();
  player.policy = ContentGeometryPolicyFromSettings();
  player.atRestAspect = ContentGeometryAtRestFromSettings();
  const EffectiveGeometry played{ResolveEffectiveGeometry(player)};

  EXPECT_EQ(played.label, library.label);
  EXPECT_EQ(played.source, library.source);
  EXPECT_FLOAT_EQ(played.aspect, library.aspect);
}

namespace
{
std::vector<std::string> CastAfterLoading(const std::string& clear)
{
  const std::string document = R"(<movie>
                                    <actor><name>First</name></actor>
                                    <actor clear=")" +
                               clear + R"("><name>Second</name></actor>
                                  </movie>)";
  CXBMCTinyXML doc;
  doc.Parse(document, TIXML_ENCODING_UNKNOWN);

  CVideoInfoTag details;
  EXPECT_TRUE(details.Load(doc.RootElement(), true, false));

  std::vector<std::string> names;
  for (const auto& actor : details.m_cast)
    names.push_back(actor.strName);
  return names;
}
} // unnamed namespace

TEST(TestVideoInfoTag, ActorClearTrueStartsTheCastAgainFromThatActor)
{
  EXPECT_EQ(std::vector<std::string>{"Second"}, CastAfterLoading("true"));
}

TEST(TestVideoInfoTag, ActorClearFalseKeepsTheCast)
{
  EXPECT_EQ((std::vector<std::string>{"First", "Second"}), CastAfterLoading("false"));
}
