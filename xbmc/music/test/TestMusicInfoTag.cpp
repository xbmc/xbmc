/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "music/Album.h"
#include "music/Artist.h"
#include "music/tags/MusicInfoTag.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/XMLUtils.h"

#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// Loading still uses TinyXML1
template<typename T>
bool LoadSaved(T& details, const tinyxml2::XMLElement* saved)
{
  CXBMCTinyXML doc;
  doc.Parse(XMLUtils::NodeStringSerialization(saved, XMLUtils::SerializationFormat::COMPACT));
  return details.Load(doc.RootElement());
}

template<typename T>
void CheckNfoVersion(T& details, const char* root)
{
  CXBMCTinyXML2 saved;
  ASSERT_TRUE(details.Save(&saved, root, "/music/"));
  ASSERT_NE(nullptr, saved.RootElement());
  EXPECT_STREQ(root, saved.RootElement()->Value());
  EXPECT_STREQ("0", saved.RootElement()->Attribute("version"));
  int version = -1;
  EXPECT_EQ(tinyxml2::XML_SUCCESS, saved.RootElement()->QueryIntAttribute("version", &version));
  EXPECT_EQ(0, version);

  T reloaded;
  ASSERT_TRUE(LoadSaved(reloaded, saved.RootElement()));
  CXBMCTinyXML2 containerDoc;
  tinyxml2::XMLElement* container = containerDoc.NewElement("musicdb");
  containerDoc.InsertEndChild(container);
  ASSERT_TRUE(reloaded.Save(container, root, "/music/"));
  EXPECT_EQ(nullptr, container->Attribute("version"));
  EXPECT_TRUE(
      XMLUtils::AreNodesSerializationsEqual(saved.RootElement(), container->FirstChildElement()));

  saved.RootElement()->DeleteAttribute("version");
  T unversioned;
  ASSERT_TRUE(LoadSaved(unversioned, saved.RootElement()));
  CXBMCTinyXML2 unrelated;
  ASSERT_TRUE(unversioned.Save(&unrelated, "details", "/music/"));
  EXPECT_EQ(nullptr, unrelated.RootElement()->Attribute("version"));
  unrelated.RootElement()->SetValue(root);
  EXPECT_TRUE(XMLUtils::AreNodesSerializationsEqual(saved.RootElement(), unrelated.RootElement()));
}
} // namespace

TEST(TestMusicInfoTag, ArtistNfoVersionZero)
{
  CXBMCTinyXML input;
  const std::string document =
      "<artist><name>Test artist</name><biography>Test biography</biography>"
      "<album><title>Test album</title><year>2001</year></album></artist>";
  input.Parse(document);
  CArtist artist;
  ASSERT_TRUE(artist.Load(input.RootElement()));
  EXPECT_EQ("Test artist", artist.strArtist);
  EXPECT_EQ("Test biography", artist.strBiography);
  ASSERT_EQ(1u, artist.discography.size());
  EXPECT_EQ("Test album", artist.discography.front().strAlbum);
  CheckNfoVersion(artist, "artist");

  CXBMCTinyXML2 saved;
  ASSERT_TRUE(artist.Save(&saved, "artist", ""));
  ASSERT_NE(nullptr, saved.RootElement()->FirstChildElement("album"));
  EXPECT_EQ(nullptr, saved.RootElement()->FirstChildElement("album")->Attribute("version"));
}

TEST(TestMusicInfoTag, AlbumNfoVersionZero)
{
  CXBMCTinyXML input;
  const std::string document = "<album><title>Test album</title><review>Test review</review>"
                               "<rating>7.5</rating><votes>123</votes></album>";
  input.Parse(document);
  CAlbum album;
  ASSERT_TRUE(album.Load(input.RootElement()));
  EXPECT_EQ("Test album", album.strAlbum);
  EXPECT_EQ("Test review", album.strReview);
  EXPECT_FLOAT_EQ(7.5f, album.fRating);
  EXPECT_EQ(123, album.iVotes);
  CheckNfoVersion(album, "album");
}

namespace
{
std::string Normalized(std::string_view xml)
{
  CXBMCTinyXML2 doc;
  doc.Parse(xml);
  return XMLUtils::NodeStringSerialization(doc.RootElement(),
                                           XMLUtils::SerializationFormat::COMPACT);
}

std::string Saved(CXBMCTinyXML2& doc)
{
  return XMLUtils::NodeStringSerialization(doc.RootElement(),
                                           XMLUtils::SerializationFormat::COMPACT);
}
} // namespace

TEST(TestMusicInfoTag, SaveAlbumPopulated)
{
  CAlbum album;
  album.strAlbum = "Tom & Jerry's \"Café\"";
  album.strMusicBrainzAlbumID = "album-mbid";
  album.strReleaseGroupMBID = "group-mbid";
  album.bScrapedMBID = true;
  album.strArtistDesc = "Artist 1 feat. Artist 2";
  album.genre = {"Rock", "Pop"};
  album.styles = {"Style"};
  album.moods = {"Mood"};
  album.themes = {"Theme"};
  album.bCompilation = true;
  album.strReview = "Review";
  album.strType = "Type";
  album.strReleaseStatus = "official";
  album.strReleaseDate = "2001-02-03";
  album.strOrigReleaseDate = "1999";
  album.strLabel = "Label";
  album.iAlbumDuration = 3600;
  album.thumbURL.SetData(R"(<thumb aspect="thumb" preview="p1.jpg">1.jpg</thumb>)"
                         R"(<thumb aspect="back">2.jpg</thumb>)");
  album.fRating = 7.5f;
  album.iUserrating = 8;
  album.iVotes = 100;
  album.artistCredits = {CArtistCredit("Artist 1", "artist1-mbid"),
                         CArtistCredit("Artist 2", "artist2-mbid")};

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(album.Save(&doc, "album", "/music/album/"));
  EXPECT_EQ(Normalized(R"(<album version="0">
  <title>Tom &amp; Jerry's "Café"</title>
  <musicbrainzalbumid>album-mbid</musicbrainzalbumid>
  <musicbrainzreleasegroupid>group-mbid</musicbrainzreleasegroupid>
  <scrapedmbid>true</scrapedmbid>
  <artistdesc>Artist 1 feat. Artist 2</artistdesc>
  <genre>Rock</genre>
  <genre>Pop</genre>
  <style>Style</style>
  <mood>Mood</mood>
  <theme>Theme</theme>
  <compilation>true</compilation>
  <boxset>false</boxset>
  <review>Review</review>
  <type>Type</type>
  <releasestatus>official</releasestatus>
  <releasedate>2001-02-03</releasedate>
  <originalreleasedate>1999</originalreleasedate>
  <label>Label</label>
  <duration>3600</duration>
  <thumb aspect="thumb" preview="p1.jpg">1.jpg</thumb>
  <thumb aspect="back">2.jpg</thumb>
  <path>/music/album/</path>
  <rating max="10">7.500000</rating>
  <userrating max="10">8</userrating>
  <votes>100</votes>
  <albumArtistCredits>
    <artist>Artist 1</artist>
    <musicBrainzArtistID>artist1-mbid</musicBrainzArtistID>
  </albumArtistCredits>
  <albumArtistCredits>
    <artist>Artist 2</artist>
    <musicBrainzArtistID>artist2-mbid</musicBrainzArtistID>
  </albumArtistCredits>
  <releasetype>album</releasetype>
</album>)"),
            Saved(doc));
}

TEST(TestMusicInfoTag, SaveArtistPopulated)
{
  CArtist artist;
  artist.strArtist = "Tom & Jerry's \"Band\"";
  artist.strMusicBrainzArtistID = "artist-mbid";
  artist.strSortName = "Band, The";
  artist.strType = "Group";
  artist.strGender = "Other";
  artist.strDisambiguation = "Disambiguation";
  artist.genre = {"Rock"};
  artist.styles = {"Style"};
  artist.moods = {"Mood"};
  artist.yearsActive = {"1990s", "2000s"};
  artist.instruments = {"Guitar"};
  artist.strBorn = "1970";
  artist.strFormed = "1990";
  artist.strBiography = "Biography";
  artist.strDied = "2020";
  artist.strDisbanded = "2010";
  artist.thumbURL.SetData(R"(<thumb aspect="thumb" preview="p1.jpg">1.jpg</thumb>)"
                          R"(<thumb aspect="fanart">2.jpg</thumb>)");
  artist.discography = {{"Album 1", "2001", "group1-mbid"}, {"Album 2", "2002", "group2-mbid"}};
  artist.videolinks = {{"Song", "track-mbid", "http://video/", "http://thumb/"}};

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(artist.Save(&doc, "artist", "/music/artist/"));
  EXPECT_EQ(Normalized(R"(<artist version="0">
  <name>Tom &amp; Jerry's "Band"</name>
  <musicBrainzArtistID>artist-mbid</musicBrainzArtistID>
  <sortname>Band, The</sortname>
  <type>Group</type>
  <gender>Other</gender>
  <disambiguation>Disambiguation</disambiguation>
  <genre>Rock</genre>
  <style>Style</style>
  <mood>Mood</mood>
  <yearsactive>1990s</yearsactive>
  <yearsactive>2000s</yearsactive>
  <instruments>Guitar</instruments>
  <born>1970</born>
  <formed>1990</formed>
  <biography>Biography</biography>
  <died>2020</died>
  <disbanded>2010</disbanded>
  <thumb aspect="thumb" preview="p1.jpg">1.jpg</thumb>
  <thumb aspect="fanart">2.jpg</thumb>
  <path>/music/artist/</path>
  <album>
    <title>Album 1</title>
    <year>2001</year>
    <musicbrainzreleasegroupid>group1-mbid</musicbrainzreleasegroupid>
  </album>
  <album>
    <title>Album 2</title>
    <year>2002</year>
    <musicbrainzreleasegroupid>group2-mbid</musicbrainzreleasegroupid>
  </album>
  <videourl>
    <title>Song</title>
    <musicbrainztrackid>track-mbid</musicbrainztrackid>
    <url>http://video/</url>
    <thumburl>http://thumb/</thumburl>
  </videourl>
</artist>)"),
            Saved(doc));
}

namespace
{
CArtist ScrapedArtist(const std::string& mbid)
{
  CArtist artist;
  artist.strMusicBrainzArtistID = mbid;
  artist.bScrapedMBID = true;
  artist.strType = "Person";
  artist.strGender = "Male";
  artist.strDisambiguation = "Disambiguation";
  artist.genre = {"Rock"};
  artist.strBiography = "Biography";
  artist.styles = {"Style"};
  artist.moods = {"Mood"};
  artist.instruments = {"Guitar"};
  artist.strBorn = "1940";
  artist.strFormed = "1960";
  artist.strDied = "1980";
  artist.strDisbanded = "1970";
  artist.yearsActive = {"1960s"};
  return artist;
}

void ExpectSameDetails(const CArtist& expected, const CArtist& actual)
{
  EXPECT_EQ(expected.strType, actual.strType);
  EXPECT_EQ(expected.strGender, actual.strGender);
  EXPECT_EQ(expected.strDisambiguation, actual.strDisambiguation);
  EXPECT_EQ(expected.genre, actual.genre);
  EXPECT_EQ(expected.strBiography, actual.strBiography);
  EXPECT_EQ(expected.styles, actual.styles);
  EXPECT_EQ(expected.moods, actual.moods);
  EXPECT_EQ(expected.instruments, actual.instruments);
  EXPECT_EQ(expected.strBorn, actual.strBorn);
  EXPECT_EQ(expected.strFormed, actual.strFormed);
  EXPECT_EQ(expected.strDied, actual.strDied);
  EXPECT_EQ(expected.strDisbanded, actual.strDisbanded);
  EXPECT_EQ(expected.yearsActive, actual.yearsActive);
}
} // namespace

TEST(TestMusicInfoTag, MergeScrapedArtistKeepsWhatTheSameArtistsScrapeLacks)
{
  CArtist artist = ScrapedArtist("artist-mbid");
  CArtist scraped;
  scraped.strMusicBrainzArtistID = "artist-mbid";
  scraped.strBiography = "New biography";
  scraped.genre = {"Pop"};

  artist.MergeScrapedArtist(scraped);

  CArtist expected = ScrapedArtist("artist-mbid");
  expected.strBiography = "New biography";
  expected.genre = {"Pop"};
  ExpectSameDetails(expected, artist);
}

TEST(TestMusicInfoTag, MergeScrapedArtistReplacesAllWithoutTheSameMBID)
{
  for (const std::string mbid : {"other-mbid", ""})
  {
    SCOPED_TRACE(mbid);
    CArtist artist = ScrapedArtist("artist-mbid");
    CArtist scraped;
    scraped.strMusicBrainzArtistID = mbid;
    scraped.strBiography = "Other biography";

    artist.MergeScrapedArtist(scraped);

    ExpectSameDetails(scraped, artist);
  }
}

TEST(TestMusicInfoTag, MergeScrapedArtistReplacesAllWhenBothMBIDsAreMissing)
{
  CArtist artist = ScrapedArtist("");
  CArtist scraped;
  scraped.strBiography = "Other biography";

  artist.MergeScrapedArtist(scraped);

  ExpectSameDetails(scraped, artist);
}

TEST(TestMusicInfoTag, MergeScrapedArtistOverrideKeepsMissingDetails)
{
  CArtist artist = ScrapedArtist("artist-mbid");
  CArtist scraped;
  scraped.strMusicBrainzArtistID = "artist-mbid";
  scraped.strBiography = "New biography";

  artist.MergeScrapedArtist(scraped, true);

  CArtist expected = ScrapedArtist("artist-mbid");
  expected.strBiography = "New biography";

  ExpectSameDetails(expected, artist);
}

TEST(TestMusicInfoTag, TrimmingGenresTrimsTheTagsOwnCopies)
{
  MUSIC_INFO::CMusicInfoTag tag;
  tag.SetGenre(std::vector<std::string>{" Rock ", "Pop "}, true);
  EXPECT_EQ(tag.GetGenre(), (std::vector<std::string>{"Rock", "Pop"}));
}
