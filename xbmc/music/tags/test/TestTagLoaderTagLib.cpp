/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "music/tags/MusicInfoTag.h"
#include "music/tags/TagLoaderTagLib.h"
#include "test/TestUtils.h"

#include <gtest/gtest.h>
#include <taglib/apetag.h>
#include <taglib/asftag.h>
#include <taglib/id3v1genres.h>
#include <taglib/id3v1tag.h>
#include <taglib/id3v2tag.h>
#include <taglib/mp4tag.h>
#include <taglib/tpropertymap.h>
#include <taglib/xiphcomment.h>

using namespace TagLib;
using namespace MUSIC_INFO;

template <typename T>
class TestTagParser : public ::testing::Test, public CTagLoaderTagLib {
   public:
     T value_;
};


typedef ::testing::Types<ID3v2::Tag, ID3v1::Tag, ASF::Tag, APE::Tag, Ogg::XiphComment, MP4::Tag> TagTypes;
TYPED_TEST_SUITE(TestTagParser, TagTypes);

TYPED_TEST(TestTagParser, ParsesBasicTag) {
  // Create a basic tag
  TypeParam *tg  = &this->value_;
  // Configure a basic tag..
  tg->setTitle ("title");
  tg->setArtist ("artist");
  tg->setAlbum ("album");
  tg->setComment("comment");
  tg->setGenre("Jazz");
  tg->setYear (1985);
  tg->setTrack (2);

  CMusicInfoTag tag;
  EXPECT_TRUE(CTagLoaderTagLib::ParseTag<TypeParam>(tg, NULL, tag));

  EXPECT_EQ(1985, tag.GetYear());
  EXPECT_EQ(2, tag.GetTrackNumber());
  EXPECT_EQ(1u, tag.GetArtist().size());
  if (!tag.GetArtist().empty())
  {
    EXPECT_EQ("artist", tag.GetArtist().front());
  }
  EXPECT_EQ("album", tag.GetAlbum());
  EXPECT_EQ("comment", tag.GetComment());
  EXPECT_EQ(1u, tag.GetGenre().size());
  if (!tag.GetGenre().empty())
  {
    EXPECT_EQ("Jazz", tag.GetGenre().front());
  }
  EXPECT_EQ("title", tag.GetTitle());
}


TYPED_TEST(TestTagParser, HandleNullTag) {
  // A Null tag should not parse, and not break us either
  CMusicInfoTag tag;
  EXPECT_FALSE(CTagLoaderTagLib::ParseTag<TypeParam>(NULL, NULL, tag));
}

template<typename T, size_t N>
T * end(T (&ra)[N]) {
      return ra + N;
}

const char *tags[] = { "APIC", "ASPI", "COMM", "COMR", "ENCR", "EQU2",
  "ETCO", "GEOB", "GRID", "LINK", "MCDI", "MLLT", "OWNE", "PRIV", "PCNT",
  "POPM", "POSS", "RBUF", "RVA2", "RVRB", "SEEK", "SIGN", "SYLT",
  "SYTC", "TALB", "TBPM", "TCOM", "TCON", "TCOP", "TDEN", "TDLY", "TDOR",
  "TDRC", "TDRL", "TDTG", "TENC", "TEXT", "TFLT", "TIPL", "TIT1", "TIT2",
  "TIT3", "TKEY", "TLAN", "TLEN", "TMCL", "TMED", "TMOO", "TOAL", "TOFN",
  "TOLY", "TOPE", "TOWN", "TPE1", "TPE2", "TPE3", "TPE4", "TPOS", "TPRO",
  "TPUB", "TRCK", "TRSN", "TRSO", "TSOA", "TSOP", "TSOT", "TSRC", "TSSE",
  "TSST", "TXXX", "UFID", "USER", "USLT", "WCOM", "WCOP", "WOAF", "WOAR",
  "WOAS", "WORS", "WPAY", "WPUB", "WXXX",  "ARTIST", "ARTISTS",
  "ALBUMARTIST" , "ALBUM ARTIST", "ALBUMARTISTS" , "ALBUM ARTISTS", "ALBUM",
  "TITLE", "TRACKNUMBER" "TRACK", "DISCNUMBER" "DISC", "YEAR", "GENRE",
  "COMMENT", "CUESHEET", "ENCODEDBY", "COMPILATION", "LYRICS",
  "REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_TRACK_PEAK",
  "REPLAYGAIN_ALBUM_PEAK", "MUSICBRAINZ_ARTISTID",
  "MUSICBRAINZ_ALBUMARTISTID", "RATING", "MUSICBRAINZ_ALBUMARTIST",
  "MUSICBRAINZ_ALBUMID", "MUSICBRAINZ_RELEASETRACKID", "MUSICBRAINZ_TRACKID",
  "METADATA_BLOCK_PICTURE", "COVERART"
};


// This test exposes a bug in taglib library (#670) so for now we will not run it for all tag types
// See https://github.com/taglib/taglib/issues/670 for details.
typedef ::testing::Types<ID3v2::Tag, ID3v1::Tag, ASF::Tag, APE::Tag, Ogg::XiphComment> EmptyPropertiesTagTypes;
template <typename T>
class EmptyTagParser : public ::testing::Test, public CTagLoaderTagLib {
  public:
    T value_;
};
TYPED_TEST_SUITE(EmptyTagParser, EmptyPropertiesTagTypes);

TYPED_TEST(EmptyTagParser, EmptyProperties) {
  TypeParam *tg  = &this->value_;
  CMusicInfoTag tag;
  PropertyMap props;
  int tagcount = end(tags) - tags;
  for(int i = 0; i < tagcount; i++) {
    props.insert(tags[i], StringList());
  }

  // Even though all the properties are empty, we shouldn't
  // crash
  EXPECT_TRUE(CTagLoaderTagLib::ParseTag<TypeParam>(tg, NULL, tag));
}



TYPED_TEST(TestTagParser, FooProperties) {
  TypeParam *tg  = &this->value_;
  CMusicInfoTag tag;
  PropertyMap props;
  int tagcount = end(tags) - tags;
  for(int i = 0; i < tagcount; i++) {
    props.insert(tags[i], String("foo"));
  }
  tg->setProperties(props);

  EXPECT_TRUE(CTagLoaderTagLib::ParseTag<TypeParam>(tg, NULL, tag));
  EXPECT_EQ(0, tag.GetYear());
  EXPECT_EQ(0, tag.GetTrackNumber());
  EXPECT_EQ(1u, tag.GetArtist().size());
  if (!tag.GetArtist().empty())
  {
    EXPECT_EQ("foo", tag.GetArtist().front());
  }
  EXPECT_EQ("foo", tag.GetAlbum());
  EXPECT_EQ("foo", tag.GetComment());
  if (!tag.GetGenre().empty())
  {
    EXPECT_EQ("foo", tag.GetGenre().front());
  }
  EXPECT_EQ("foo", tag.GetTitle());
}

class TestTagLoaderTagLib : public ::testing::Test, public CTagLoaderTagLib {};
TEST_F(TestTagLoaderTagLib, SetGenre)
{
  CMusicInfoTag tag, tag2;
  const char *genre_nr[] = {"0", "2", "4"};
  const char *names[] = { "Jazz", "Funk", "Ska" };
  std::vector<std::string> genres(genre_nr, end(genre_nr));
  std::vector<std::string> named_genre(names, end(names));

  CTagLoaderTagLib::SetGenre(tag, genres);
  EXPECT_EQ(3u, tag.GetGenre().size());
  EXPECT_EQ("Blues", tag.GetGenre()[0]);
  EXPECT_EQ("Country", tag.GetGenre()[1]);
  EXPECT_EQ("Disco", tag.GetGenre()[2]);

  CTagLoaderTagLib::SetGenre(tag2, named_genre);
  EXPECT_EQ(3u, tag2.GetGenre().size());
  for(int i = 0; i < 3; i++)
    EXPECT_EQ(names[i], tag2.GetGenre()[i]);

}

TEST_F(TestTagLoaderTagLib, SplitMBID)
{
  CTagLoaderTagLib lib;

  // SplitMBID should return the vector if it's empty or longer than 1
  std::vector<std::string> values;
  EXPECT_TRUE(lib.SplitMBID(values).empty());

  values.emplace_back("1");
  values.emplace_back("2");
  EXPECT_EQ(values, lib.SplitMBID(values));

  // length 1 and invalid should return empty
  values.clear();
  values.emplace_back("invalid");
  EXPECT_TRUE(lib.SplitMBID(values).empty());

  // length 1 and valid should return the valid id
  values.clear();
  values.emplace_back("0383dadf-2a4e-4d10-a46a-e9e041da8eb3");
  EXPECT_EQ(lib.SplitMBID(values), values);

  // case shouldn't matter
  values.clear();
  values.emplace_back("0383DaDf-2A4e-4d10-a46a-e9e041da8eb3");
  EXPECT_EQ(lib.SplitMBID(values).size(), 1u);
  EXPECT_STREQ(lib.SplitMBID(values)[0].c_str(), "0383dadf-2a4e-4d10-a46a-e9e041da8eb3");

  // valid with some stuff off the end or start should return valid
  values.clear();
  values.emplace_back("foo0383dadf-2a4e-4d10-a46a-e9e041da8eb3 blah");
  EXPECT_EQ(lib.SplitMBID(values).size(), 1u);
  EXPECT_STREQ(lib.SplitMBID(values)[0].c_str(), "0383dadf-2a4e-4d10-a46a-e9e041da8eb3");

  // two valid with various separators
  values.clear();
  values.emplace_back("0383dadf-2a4e-4d10-a46a-e9e041da8eb3;53b106e7-0cc6-42cc-ac95-ed8d30a3a98e");
  std::vector<std::string> result = lib.SplitMBID(values);
  EXPECT_EQ(result.size(), 2u);
  EXPECT_STREQ(result[0].c_str(), "0383dadf-2a4e-4d10-a46a-e9e041da8eb3");
  EXPECT_STREQ(result[1].c_str(), "53b106e7-0cc6-42cc-ac95-ed8d30a3a98e");

  values.clear();
  values.emplace_back("0383dadf-2a4e-4d10-a46a-e9e041da8eb3/53b106e7-0cc6-42cc-ac95-ed8d30a3a98e");
  result = lib.SplitMBID(values);
  EXPECT_EQ(result.size(), 2u);
  EXPECT_STREQ(result[0].c_str(), "0383dadf-2a4e-4d10-a46a-e9e041da8eb3");
  EXPECT_STREQ(result[1].c_str(), "53b106e7-0cc6-42cc-ac95-ed8d30a3a98e");

  values.clear();
  values.emplace_back("0383dadf-2a4e-4d10-a46a-e9e041da8eb3 / 53b106e7-0cc6-42cc-ac95-ed8d30a3a98e; ");
  result = lib.SplitMBID(values);
  EXPECT_EQ(result.size(), 2u);
  EXPECT_STREQ(result[0].c_str(), "0383dadf-2a4e-4d10-a46a-e9e041da8eb3");
  EXPECT_STREQ(result[1].c_str(), "53b106e7-0cc6-42cc-ac95-ed8d30a3a98e");
}

/*! .mp2 holds MPEG-1 Layer II, which TagLib's MPEG reader parses exactly as Layer III. */
TEST(TestTagLoaderTagLibMp2, ReadsID3v2FromALayerIIFile)
{
  const std::string path = XBMC_REF_FILE_PATH("xbmc/music/tags/test/testdata/tagged.mp2");

  CMusicInfoTag tag;
  CTagLoaderTagLib loader;
  ASSERT_TRUE(loader.Load(path, tag, ""));

  EXPECT_TRUE(tag.Loaded());
  EXPECT_EQ("The Test Tone", tag.GetTitle());
  EXPECT_EQ("The Test Band", tag.GetArtistString());
  EXPECT_EQ("Live At The Test Venue", tag.GetAlbum());
}
