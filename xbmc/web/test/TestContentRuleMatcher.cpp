/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/URIUtils.h"
#include "web/filters/ContentFilterViews.h"
#include "web/filters/ContentRuleMatcher.h"
#include "web/filters/ContentRules.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
constexpr const char* NEWS = "https://www.news.example/";
constexpr uint32_t UNKNOWN = RESOURCE_SCRIPT | RESOURCE_FETCH | RESOURCE_OTHER;

std::unique_ptr<CContentRuleMatcher> Converted(std::string_view filters)
{
  auto matcher = std::make_unique<CContentRuleMatcher>();
  EXPECT_TRUE(matcher->Load(ConvertAdblockFilters(filters).json));
  return matcher;
}

ContentLoad Load(const std::string& url, uint32_t types, const std::string& top = NEWS)
{
  return {url, top, types};
}

ContentLoad Document(const std::string& url)
{
  return {url, url, RESOURCE_TOP_DOCUMENT};
}

using Selectors = std::vector<std::string>;
} // namespace

TEST(TestContentRuleMatcher, AHostFilterBlocksTheHostAndItsSubdomains)
{
  const auto matcher = Converted("||ads.example^\n");

  EXPECT_TRUE(matcher->Blocks(Load("https://ads.example/banner.png", RESOURCE_IMAGE)));
  EXPECT_TRUE(matcher->Blocks(Load("https://cdn.ads.example:8080/x.js", RESOURCE_SCRIPT)));
  EXPECT_FALSE(matcher->Blocks(Load("https://ads.example.org/x.js", RESOURCE_SCRIPT)));
  EXPECT_FALSE(matcher->Blocks(Load("https://notads.example/x.js", RESOURCE_SCRIPT)));
  EXPECT_FALSE(
      matcher->Blocks(Load("https://news.example/?next=https://ads.example/", RESOURCE_SCRIPT)));
}

TEST(TestContentRuleMatcher, AFilterWithoutAHostMatchesTheWholeAddress)
{
  const auto matcher = Converted("/banner/ads/*\n/Promo-$match-case\n");

  EXPECT_TRUE(matcher->Blocks(Load("https://x.example/banner/ads/1.png", RESOURCE_IMAGE)));
  EXPECT_TRUE(matcher->Blocks(Load("https://x.example/BANNER/ADS/1.png", RESOURCE_IMAGE)));
  EXPECT_FALSE(matcher->Blocks(Load("https://x.example/banner/ad/1.png", RESOURCE_IMAGE)));
  EXPECT_TRUE(matcher->Blocks(Load("https://x.example/Promo-1.png", RESOURCE_IMAGE)));
  EXPECT_FALSE(matcher->Blocks(Load("https://x.example/promo-1.png", RESOURCE_IMAGE)));
}

TEST(TestContentRuleMatcher, AnExceptionCancelsTheBlocksBeforeIt)
{
  const auto matcher = Converted("||ads.example^\n@@||ads.example/allowed/\n");

  EXPECT_FALSE(matcher->Blocks(Load("https://ads.example/allowed/a.png", RESOURCE_IMAGE)));
  EXPECT_TRUE(matcher->Blocks(Load("https://ads.example/other.png", RESOURCE_IMAGE)));
}

TEST(TestContentRuleMatcher, AnImportantFilterBlocksDespiteAnException)
{
  EXPECT_TRUE(Converted("||ads.example^$important\n@@||ads.example^\n")
                  ->Blocks(Load("https://ads.example/a.js", RESOURCE_SCRIPT)));
  EXPECT_FALSE(Converted("||ads.example^\n@@||ads.example^\n")
                   ->Blocks(Load("https://ads.example/a.js", RESOURCE_SCRIPT)));
}

TEST(TestContentRuleMatcher, ResourceTypesLimitAFilter)
{
  const auto matcher = Converted("||ads.example^$image\n");

  EXPECT_TRUE(matcher->Blocks(Load("https://ads.example/a", RESOURCE_IMAGE)));
  EXPECT_FALSE(matcher->Blocks(Load("https://ads.example/a", RESOURCE_SCRIPT)));
  EXPECT_TRUE(matcher->Blocks(Load("https://ads.example/a", RESOURCE_SCRIPT | RESOURCE_IMAGE)));
  EXPECT_FALSE(matcher->Blocks(Load("https://ads.example/", RESOURCE_TOP_DOCUMENT)));
}

TEST(TestContentRuleMatcher, AThirdPartyFilterBlocksOnlyLoadsForOtherSites)
{
  const auto matcher = Converted("||tracker.example^$third-party\n||tracker.co.uk^$third-party\n");

  EXPECT_FALSE(matcher->Blocks(
      Load("https://cdn.tracker.example/t.js", RESOURCE_SCRIPT, "https://www.tracker.example/")));
  EXPECT_TRUE(matcher->Blocks(Load("https://cdn.tracker.example/t.js", RESOURCE_SCRIPT)));
  EXPECT_TRUE(matcher->Blocks(
      Load("https://tracker.co.uk/t.js", RESOURCE_SCRIPT, "https://shop.co.uk/basket")));
  EXPECT_FALSE(matcher->Blocks(
      Load("https://tracker.co.uk/t.js", RESOURCE_SCRIPT, "https://www.tracker.co.uk/")));
}

TEST(TestContentRuleMatcher, DomainOptionsLimitAFilterToTheSitesOfTheTopDocument)
{
  const auto matcher = Converted("/ad-frame.$domain=news.example|~sports.news.example\n");
  const std::string frame = "https://cdn.other.example/ad-frame.html";

  EXPECT_TRUE(matcher->Blocks(Load(frame, RESOURCE_CHILD_DOCUMENT)));
  EXPECT_FALSE(
      matcher->Blocks(Load(frame, RESOURCE_CHILD_DOCUMENT, "https://sports.news.example/live")));
  EXPECT_FALSE(matcher->Blocks(Load(frame, RESOURCE_CHILD_DOCUMENT, "https://other.example/")));
}

TEST(TestContentRuleMatcher, ADocumentExceptionAllowsEveryLoadOfItsPages)
{
  const auto matcher = Converted("||ads.example^$important\n@@||trusted.example^$document\n");

  EXPECT_FALSE(matcher->Blocks(
      Load("https://ads.example/a.js", RESOURCE_SCRIPT, "https://trusted.example/page")));
  EXPECT_TRUE(matcher->Blocks(Load("https://ads.example/a.js", RESOURCE_SCRIPT)));
}

TEST(TestContentRuleMatcher, GenericAndSiteFiltersHideElements)
{
  const auto matcher = Converted("##.ad-banner\nnews.example##.sidebar-ad\n");

  EXPECT_EQ(matcher->HiddenSelectors(Document(NEWS)), (Selectors{".ad-banner", ".sidebar-ad"}));
  EXPECT_EQ(matcher->HiddenSelectors(Document("https://other.example/")), Selectors{".ad-banner"});
}

TEST(TestContentRuleMatcher, ElementHidingExceptionsKeepTheElementsOfADocument)
{
  const std::string filters = "##.ad-banner\nnews.example##.sidebar-ad\n";

  EXPECT_TRUE(
      Converted(filters + "@@||news.example^$elemhide\n")->HiddenSelectors(Document(NEWS)).empty());
  EXPECT_EQ(Converted(filters + "@@||news.example^$generichide\n")->HiddenSelectors(Document(NEWS)),
            Selectors{".sidebar-ad"});
  EXPECT_EQ(Converted(filters + "news.example#@#.ad-banner\n")->HiddenSelectors(Document(NEWS)),
            Selectors{".sidebar-ad"});
}

TEST(TestContentRuleMatcher, AnElementHidingExceptionForSomeSitesKeepsTheOthersHidden)
{
  const auto matcher = Converted("##.ad-banner\n@@$generichide,domain=news.example\n");

  EXPECT_TRUE(matcher->HiddenSelectors(Document(NEWS)).empty());
  EXPECT_EQ(matcher->HiddenSelectors(Document("https://other.example/")), Selectors{".ad-banner"});
  EXPECT_EQ(matcher->HiddenSelectors(
                {"https://frame.example/", "https://other.example/", RESOURCE_CHILD_DOCUMENT}),
            Selectors{".ad-banner"});
}

TEST(TestContentRuleMatcher, ReadsWebKitRulesAndLeavesOutWhatItDoesNotKnow)
{
  CContentRuleMatcher matcher;
  ASSERT_TRUE(matcher.Load(R"([
{"trigger":{"url-filter":"tracker","resource-type":["document"],"unless-domain":["*news.example"]},
 "action":{"type":"block"}},
{"trigger":{"url-filter":"\\.js$","if-top-url":["^https://shop\\."]},"action":{"type":"block"}},
{"trigger":{"url-filter":".*","if-frame-url":["ads"]},"action":{"type":"block"}},
{"trigger":{"url-filter":".*"},"action":{"type":"block-cookies"}},
{"trigger":{"url-filter":".*","resource-type":["no-such-type"]},"action":{"type":"block"}}
])"));

  EXPECT_EQ(matcher.Count(), 2U);
  EXPECT_EQ(matcher.Skipped(), 3U);
  EXPECT_TRUE(matcher.Blocks(
      Load("https://x.example/tracker", RESOURCE_CHILD_DOCUMENT, "https://other.example/")));
  EXPECT_FALSE(matcher.Blocks(Load("https://x.example/tracker", RESOURCE_CHILD_DOCUMENT)));
  EXPECT_FALSE(matcher.Blocks(Load("https://x.example/tracker", RESOURCE_IMAGE)));
  EXPECT_TRUE(matcher.Blocks(Load("https://x.example/a.js", UNKNOWN, "https://shop.example/")));
  EXPECT_FALSE(matcher.Blocks(Load("https://x.example/a.js", UNKNOWN)));
}

TEST(TestContentRuleMatcher, RejectsWhatIsNoListOfRules)
{
  CContentRuleMatcher matcher;
  EXPECT_FALSE(matcher.Load("{}"));
  EXPECT_FALSE(matcher.Load("[1]"));
  EXPECT_FALSE(matcher.Load("[{\"trigger\":"));
  EXPECT_TRUE(matcher.Load("[]"));
  EXPECT_EQ(matcher.Count(), 0U);
  EXPECT_FALSE(matcher.Blocks(Load("https://ads.example/", RESOURCE_IMAGE)));
}

TEST(TestContentRuleMatcher, GuessesTheTypesOfALoadFromItsRequest)
{
  EXPECT_EQ(GuessContentResourceTypes(true, "GET", "text/html", "https://a.example/", false, false),
            RESOURCE_TOP_DOCUMENT);
  EXPECT_EQ(GuessContentResourceTypes(false, "GET", "text/html,application/xhtml+xml,*/*;q=0.8",
                                      "https://a.example/frame", false, false),
            RESOURCE_CHILD_DOCUMENT);
  EXPECT_EQ(GuessContentResourceTypes(false, "GET", "text/css,*/*;q=0.1", "https://a.example/s",
                                      false, false),
            RESOURCE_STYLE_SHEET);
  EXPECT_EQ(GuessContentResourceTypes(false, "GET", "image/avif,image/webp,*/*",
                                      "https://a.example/p", false, false),
            RESOURCE_IMAGE);
  EXPECT_EQ(GuessContentResourceTypes(false, "GET", "*/*", "https://a.example/v", true, false),
            RESOURCE_MEDIA);
  EXPECT_EQ(
      GuessContentResourceTypes(false, "GET", "*/*", "https://a.example/lib.JS?v=2", false, false),
      RESOURCE_SCRIPT);
  EXPECT_EQ(
      GuessContentResourceTypes(false, "GET", "*/*", "https://a.example/f.woff2#x", false, false),
      RESOURCE_FONT);
  EXPECT_EQ(
      GuessContentResourceTypes(false, "GET", "*/*", "https://a.example/a.b/api", false, false),
      UNKNOWN);
  EXPECT_EQ(GuessContentResourceTypes(false, "GET", "", "https://a.example", false, false),
            UNKNOWN);
  EXPECT_EQ(GuessContentResourceTypes(false, "POST", "*/*", "https://a.example/b.js", false, false),
            RESOURCE_FETCH);
  EXPECT_EQ(GuessContentResourceTypes(false, "POST", "*/*", "https://a.example/p", false, true),
            RESOURCE_PING);
}

// EasyPrivacy's rule for every third-party ping: its filter "*$ping,third-party" and the rule its
// converted list holds
TEST(TestContentRuleMatcher, ARuleForPingsBlocksOnlyPings)
{
  const std::string licenceUrl = "https://drm.ors.at/acquire-license/widevine";
  const std::string pingUrl = "https://count.example/hit";
  const std::string top = "https://orfhbbtv.orf.at/orf/tvthek24/index.html";
  const ContentLoad fetched = Load(
      licenceUrl, GuessContentResourceTypes(false, "GET", "*/*", licenceUrl, false, false), top);
  const ContentLoad posted = Load(
      licenceUrl, GuessContentResourceTypes(false, "POST", "*/*", licenceUrl, false, false), top);
  const ContentLoad pinged =
      Load(pingUrl, GuessContentResourceTypes(false, "POST", "*/*", pingUrl, false, true), top);

  CContentRuleMatcher rule;
  ASSERT_TRUE(rule.Load(R"([{"trigger":{"url-filter":".*","load-type":["third-party"],)"
                        R"("resource-type":["ping"]},"action":{"type":"block"}}])"));
  const auto filter = Converted("*$ping,third-party\n");

  for (const CContentRuleMatcher* matcher : {&rule, filter.get()})
  {
    EXPECT_FALSE(matcher->Blocks(fetched));
    EXPECT_FALSE(matcher->Blocks(posted));
    EXPECT_TRUE(matcher->Blocks(pinged));
  }
}

TEST(TestContentRuleMatcher, ApproximatesRegistrableDomains)
{
  EXPECT_EQ(ApproximateRegistrableDomain("www.news.example"), "news.example");
  EXPECT_EQ(ApproximateRegistrableDomain("news.example"), "news.example");
  EXPECT_EQ(ApproximateRegistrableDomain("www.bbc.co.uk"), "bbc.co.uk");
  EXPECT_EQ(ApproximateRegistrableDomain("tvthek.orf.at"), "orf.at");
  EXPECT_EQ(ApproximateRegistrableDomain("a.b.gv.at"), "b.gv.at");
  EXPECT_EQ(ApproximateRegistrableDomain("localhost"), "localhost");
  EXPECT_EQ(ApproximateRegistrableDomain("192.168.1.10"), "192.168.1.10");
  EXPECT_EQ(ApproximateRegistrableDomain("[::1]"), "[::1]");
}

class TestContentFilterViews : public testing::Test
{
protected:
  void SetUp() override
  {
    m_directory = CSpecialProtocol::TranslatePath("special://temp/contentfilterviews-test/");
    XFILE::CDirectory::RemoveRecursive(m_directory);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_directory));
  }

  void TearDown() override { XFILE::CDirectory::RemoveRecursive(m_directory); }

  std::string Store(const std::string& name, std::string_view filters)
  {
    const std::string path = URIUtils::AddFileToFolder(m_directory, name);
    const std::string rules = ConvertAdblockFilters(filters).json;
    XFILE::CFile file;
    EXPECT_TRUE(file.OpenForWrite(path, true));
    EXPECT_EQ(static_cast<ssize_t>(rules.size()), file.Write(rules.data(), rules.size()));
    return path;
  }

  std::string m_directory;
};

TEST_F(TestContentFilterViews, AViewWaitsForItsListsAndUsesTheirNewestRules)
{
  CContentFilterViews views;
  WebViewSetup setup;
  setup.contentFilterLists = {"easylist"};
  setup.contentFilters = {{"app.txt", ConvertAdblockFilters("||app.example^\n").json}};
  ASSERT_TRUE(views.AddView(1, setup));
  EXPECT_FALSE(views.Created(1));

  std::vector<WebViewId> created;
  EXPECT_TRUE(views.SetList("easylist", Store("easylist.json", "||ads.example^\n"), created));
  EXPECT_EQ(created, std::vector<WebViewId>{1});
  EXPECT_TRUE(views.Blocks(1, Load("https://ads.example/a.js", RESOURCE_SCRIPT)));
  EXPECT_TRUE(views.Blocks(1, Load("https://app.example/a.js", RESOURCE_SCRIPT)));
  EXPECT_FALSE(views.Blocks(1, Load("https://other.example/a.js", RESOURCE_SCRIPT)));

  created.clear();
  EXPECT_TRUE(views.SetList("easylist", Store("easylist.json", "||other.example^\n"), created));
  EXPECT_TRUE(created.empty());
  EXPECT_FALSE(views.Blocks(1, Load("https://ads.example/a.js", RESOURCE_SCRIPT)));
  EXPECT_TRUE(views.Blocks(1, Load("https://other.example/a.js", RESOURCE_SCRIPT)));

  EXPECT_TRUE(views.SetList("easylist", URIUtils::AddFileToFolder(m_directory, "none"), created));
  EXPECT_TRUE(views.Blocks(1, Load("https://other.example/a.js", RESOURCE_SCRIPT)));
  views.RemoveView(1);
  EXPECT_FALSE(views.Blocks(1, Load("https://other.example/a.js", RESOURCE_SCRIPT)));
}

TEST_F(TestContentFilterViews, AListThatCannotBeReadLetsTheViewsGoOnWithoutIt)
{
  CContentFilterViews views;
  WebViewSetup setup;
  setup.contentFilterLists = {"easylist"};
  views.AddView(1, setup);
  EXPECT_FALSE(views.Created(1));

  std::vector<WebViewId> created;
  EXPECT_FALSE(views.SetList("easylist", URIUtils::AddFileToFolder(m_directory, "none"), created));
  EXPECT_EQ(created, std::vector<WebViewId>{1});
  EXPECT_TRUE(views.HasFilters(1));
  EXPECT_FALSE(views.Blocks(1, Load("https://ads.example/a.js", RESOURCE_SCRIPT)));

  views.RemoveViews();
  EXPECT_FALSE(views.HasFilters(1));
}

TEST_F(TestContentFilterViews, AViewHidesTheElementsOfAllItsRules)
{
  CContentFilterViews views;
  std::vector<WebViewId> created;
  views.SetList("easylist", Store("easylist.json", "##.ad-banner\n"), created);
  WebViewSetup setup;
  setup.contentFilterLists = {"easylist"};
  setup.contentFilters = {{"app.txt", ConvertAdblockFilters("news.example##.teaser\n").json}};
  views.AddView(2, setup);
  views.AddView(3, {});

  EXPECT_TRUE(views.Created(2));
  EXPECT_TRUE(views.HasFilters(2));
  EXPECT_FALSE(views.HasFilters(3));
  EXPECT_EQ(views.HiddenStyle(2, Document(NEWS)),
            ".ad-banner{display:none!important}\n.teaser{display:none!important}\n");
  EXPECT_EQ(views.HiddenStyle(3, Document(NEWS)), "");
}
