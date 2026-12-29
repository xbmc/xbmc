/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/ScraperUrl.h"
#include "utils/XBMCTinyXML.h"

#include <gtest/gtest.h>

TEST(TestScraperUrl, General)
{
  CScraperUrl a;
  std::string xmlstring;

  xmlstring = "<data spoof=\"blah\" gzip=\"yes\">\n"
              "  <someurl>\n"
              "  </someurl>\n"
              "  <someotherurl>\n"
              "  </someotherurl>\n"
              "</data>\n";
  EXPECT_TRUE(a.ParseFromData(xmlstring));

  const auto url = a.GetFirstUrlByType();
  EXPECT_STREQ("blah", url.m_spoof.c_str());
  EXPECT_STREQ("someurl", url.m_url.c_str());
  EXPECT_EQ(CScraperUrl::UrlType::General, url.m_type);
  EXPECT_EQ(-1, url.m_season);
}

TEST(TestScraperUrl, EpisodeGuideWithAnotherRoot)
{
  CScraperUrl url;
  EXPECT_FALSE(
      url.ParseAndAppendUrlsFromEpisodeGuide("<EpisodeGuide><url>http://x</url></EpisodeGuide>"));
  EXPECT_FALSE(
      url.ParseAndAppendUrlsFromEpisodeGuide("<episodeguides><url>http://x</url></episodeguides>"));
  EXPECT_FALSE(url.HasUrls());
  EXPECT_FALSE(url.HasData());
}

TEST(TestScraperUrl, ParseFromDataAttributes)
{
  const std::string data{
      R"(<thumb spoof="http://ref/?a=1&amp;b=2" aspect="poster" preview="http://p/ä.jpg">)"
      "http://a/b.jpg?x=1&amp;y=2</thumb>"};
  CScraperUrl url;
  EXPECT_TRUE(url.ParseFromData(data));
  EXPECT_EQ(data, url.GetData());
  ASSERT_EQ(1U, url.GetUrls().size());
  const auto& entry = url.GetUrls().front();
  EXPECT_EQ("http://a/b.jpg?x=1&y=2", entry.m_url);
  EXPECT_EQ("http://ref/?a=1&b=2", entry.m_spoof);
  EXPECT_EQ("poster", entry.m_aspect);
  EXPECT_EQ("http://p/ä.jpg", entry.m_preview);
  EXPECT_EQ(CScraperUrl::UrlType::General, entry.m_type);
  EXPECT_EQ(-1, entry.m_season);
}

TEST(TestScraperUrl, ParseFromDataSiblings)
{
  CScraperUrl url;
  EXPECT_TRUE(url.ParseFromData(
      R"(<thumb aspect="poster">a.jpg</thumb><other>x</other><thumb aspect="fanart">b.jpg</thumb>)"
      "<thumb/><thumb>c.jpg</thumb>"));
  EXPECT_EQ(R"(<thumb aspect="poster">a.jpg</thumb><thumb aspect="fanart">b.jpg</thumb>)"
            "<thumb>c.jpg</thumb>",
            url.GetData());
  ASSERT_EQ(3U, url.GetUrls().size());
  EXPECT_EQ("a.jpg", url.GetUrls()[0].m_url);
  EXPECT_EQ("b.jpg", url.GetUrls()[1].m_url);
  EXPECT_EQ("fanart", url.GetUrls()[1].m_aspect);
  EXPECT_EQ("c.jpg", url.GetUrls()[2].m_url);
  EXPECT_EQ("a.jpg", url.GetFirstThumbUrl());
}

TEST(TestScraperUrl, ParseFromDataSeason)
{
  CScraperUrl url;
  EXPECT_TRUE(url.ParseFromData(R"(<thumb type="Season" season="2" aspect="poster">s2.jpg</thumb>)"
                                R"(<thumb type="season">all.jpg</thumb>)"
                                R"(<thumb type="season" season="x">x.jpg</thumb>)"
                                R"(<thumb type="other" season="3">o.jpg</thumb>)"));
  ASSERT_EQ(4U, url.GetUrls().size());
  EXPECT_EQ(CScraperUrl::UrlType::Season, url.GetUrls()[0].m_type);
  EXPECT_EQ(2, url.GetUrls()[0].m_season);
  EXPECT_EQ(CScraperUrl::UrlType::Season, url.GetUrls()[1].m_type);
  EXPECT_EQ(-1, url.GetUrls()[1].m_season);
  EXPECT_EQ(CScraperUrl::UrlType::Season, url.GetUrls()[2].m_type);
  EXPECT_EQ(0, url.GetUrls()[2].m_season);
  EXPECT_EQ(CScraperUrl::UrlType::General, url.GetUrls()[3].m_type);
  EXPECT_EQ(-1, url.GetUrls()[3].m_season);
  EXPECT_EQ("s2.jpg", url.GetSeasonUrl(2, "poster").m_url);
  EXPECT_EQ(2U, url.GetMaxSeasonUrl());
}

TEST(TestScraperUrl, ParseFromDataNoXml)
{
  CScraperUrl url;
  EXPECT_FALSE(url.ParseFromData(""));
  EXPECT_FALSE(url.HasUrls());

  EXPECT_TRUE(url.ParseFromData("http://example.com/a.jpg"));
  EXPECT_EQ("http://example.com/a.jpg", url.GetData());
  ASSERT_EQ(1U, url.GetUrls().size());
  EXPECT_EQ("http://example.com/a.jpg", url.GetUrls().front().m_url);
}

TEST(TestScraperUrl, ParseFromDataEscapedQuotes)
{
  CScraperUrl url;
  EXPECT_TRUE(
      url.ParseFromData(R"(<thumb aspect="a&quot;b">Ocean&apos;s &quot;11&quot;.jpg</thumb>)"));
  ASSERT_EQ(1U, url.GetUrls().size());
  EXPECT_EQ(R"(Ocean's "11".jpg)", url.GetUrls().front().m_url);
  EXPECT_EQ(R"(a"b)", url.GetUrls().front().m_aspect);
  EXPECT_EQ(R"(<thumb aspect="a&quot;b">Ocean's "11".jpg</thumb>)", url.GetData());
}

TEST(TestScraperUrl, Parse)
{
  CScraperUrl url;
  url.SetData(R"(<thumb aspect="poster">a.jpg</thumb><thumb>b.jpg</thumb>)");
  EXPECT_FALSE(url.HasUrls());
  EXPECT_TRUE(url.Parse());
  EXPECT_EQ(R"(<thumb aspect="poster">a.jpg</thumb><thumb>b.jpg</thumb>)", url.GetData());
  ASSERT_EQ(2U, url.GetUrls().size());
  EXPECT_EQ("poster", url.GetUrls()[0].m_aspect);
  EXPECT_EQ("b.jpg", url.GetUrls()[1].m_url);
}

TEST(TestScraperUrl, AddParsedUrl)
{
  CScraperUrl url;
  url.AddParsedUrl("http://a/b.jpg?x=1&y=2");
  url.AddParsedUrl("s1.jpg", "poster", "http://p/s1.jpg", "http://ref", 1);
  EXPECT_EQ(R"(<thumb spoof="" aspect="" preview="">http://a/b.jpg?x=1&amp;y=2</thumb>)"
            R"(<thumb spoof="http://ref" season="1" type="season" aspect="poster" )"
            R"(preview="http://p/s1.jpg">s1.jpg</thumb>)",
            url.GetData());
  ASSERT_EQ(2U, url.GetUrls().size());
  EXPECT_EQ("http://a/b.jpg?x=1&y=2", url.GetUrls()[0].m_url);
  EXPECT_EQ(CScraperUrl::UrlType::Season, url.GetUrls()[1].m_type);
  EXPECT_EQ(1, url.GetUrls()[1].m_season);
  EXPECT_EQ("http://ref", url.GetUrls()[1].m_spoof);

  // The stored data parses back to the same urls
  CScraperUrl reparsed{url.GetData()};
  EXPECT_EQ(url.GetData(), reparsed.GetData());
  ASSERT_EQ(2U, reparsed.GetUrls().size());
  EXPECT_EQ("http://a/b.jpg?x=1&y=2", reparsed.GetUrls()[0].m_url);
  EXPECT_EQ("http://p/s1.jpg", reparsed.GetUrls()[1].m_preview);
}

TEST(TestScraperUrl, ParseAndAppendUrlsFromEpisodeGuide)
{
  CScraperUrl url;
  EXPECT_FALSE(url.ParseAndAppendUrlsFromEpisodeGuide(""));
  EXPECT_FALSE(url.ParseAndAppendUrlsFromEpisodeGuide("http://not-xml"));
  EXPECT_FALSE(url.HasUrls());

  EXPECT_TRUE(url.ParseAndAppendUrlsFromEpisodeGuide(
      R"(<episodeguide><url cache="a.json">http://x/?a=1&amp;b=2</url><url>http://y</url>)"
      "</episodeguide>"));
  EXPECT_EQ(R"(<url cache="a.json">http://x/?a=1&amp;b=2</url><url>http://y</url>)", url.GetData());
  ASSERT_EQ(2U, url.GetUrls().size());
  EXPECT_EQ("http://x/?a=1&b=2", url.GetUrls()[0].m_url);
  EXPECT_EQ("http://y", url.GetUrls()[1].m_url);

  EXPECT_TRUE(url.ParseAndAppendUrlsFromEpisodeGuide("<episodeguide>http://plain</episodeguide>"));
  EXPECT_EQ(R"(<url cache="a.json">http://x/?a=1&amp;b=2</url><url>http://y</url>)"
            "<episodeguide>http://plain</episodeguide>",
            url.GetData());
  ASSERT_EQ(3U, url.GetUrls().size());
  EXPECT_EQ("http://plain", url.GetUrls()[2].m_url);
}

TEST(TestScraperUrl, ParseAndAppendUrlCharacterReference)
{
  CXBMCTinyXML doc;
  doc.Parse(R"(<thumb aspect="a&amp;#x27;b">Ocean&amp;#x27;s.jpg</thumb>)", TIXML_ENCODING_UTF8);

  CScraperUrl url;
  EXPECT_TRUE(url.ParseAndAppendUrl(doc.RootElement()));
  ASSERT_EQ(1U, url.GetUrls().size());
  EXPECT_EQ("Ocean&#x27;s.jpg", url.GetUrls().front().m_url);
  EXPECT_EQ("a&#x27;b", url.GetUrls().front().m_aspect);

  CScraperUrl reparsed{url.GetData()};
  ASSERT_EQ(1U, reparsed.GetUrls().size());
  EXPECT_EQ("Ocean&#x27;s.jpg", reparsed.GetUrls().front().m_url);
}
