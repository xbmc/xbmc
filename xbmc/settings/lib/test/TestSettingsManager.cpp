/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "settings/lib/ISettingCallback.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "threads/Event.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XMLUtils.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

struct SettingIdentifierParseTest
{
  std::string_view settingId;
  std::string_view category;
  std::string_view setting;
};

std::ostream& operator<<(std::ostream& os, const SettingIdentifierParseTest& rhs)
{
  return os << rhs.settingId;
}

class TestParseSettingIdentifier : public testing::WithParamInterface<SettingIdentifierParseTest>,
                                   public testing::Test
{
};

SettingIdentifierParseTest SettingIdentifierParseTests[] = {
    {"categorytag.settingtag", "categorytag", "settingtag"},
    {"categorytag.settingtag.subsetting", "categorytag", "settingtag.subsetting"},
    {"test", "", "test"},
};

TEST_P(TestParseSettingIdentifier, Parse)
{
  const auto& params = GetParam();

  std::string categoryTag = "foo";
  std::string settingTag = "bar";
  EXPECT_TRUE(CSettingsManager::ParseSettingIdentifier(params.settingId, categoryTag, settingTag));
  EXPECT_EQ(params.category, categoryTag);
  EXPECT_EQ(params.setting, settingTag);
}

INSTANTIATE_TEST_SUITE_P(TestSettingsManager,
                         TestParseSettingIdentifier,
                         testing::ValuesIn(SettingIdentifierParseTests));

TEST(TestSettingsManager, ParseInvalidSettingIdentifier)
{
  std::string categoryTag = "foo";
  std::string settingTag = "bar";
  EXPECT_FALSE(CSettingsManager::ParseSettingIdentifier("", categoryTag, settingTag));
  EXPECT_FALSE(CSettingsManager::ParseSettingIdentifier(".test", categoryTag, settingTag));
  EXPECT_EQ("foo", categoryTag);
  EXPECT_EQ("bar", settingTag);
}

struct LocateSettingTest
{
  std::string_view m_document;
  std::string_view m_settingId;
  // nullopt means we expect the element to not be found
  std::optional<std::string_view> m_expectedSerialization;
};

class TestLocateSetting : public testing::WithParamInterface<LocateSettingTest>,
                          public testing::Test
{
};

LocateSettingTest LocateSettingTests[] = {
    // V1 format
    {
        R"(<settings><foo><bar>value</bar></foo></settings>)",
        "foo.bar",
        R"(<bar>value</bar>)",
    },
    {
        R"(<settings><foo><bar>value</bar></foo></settings>)",
        "foo",
        R"(<foo><bar>value</bar></foo>)",
    },
    {
        R"(<settings><foo><bar.baz>value</bar.baz></foo></settings>)",
        "foo.bar.baz",
        R"(<bar.baz>value</bar.baz>)",
    },
    {
        R"(<settings><foo><bar></bar></foo></settings>)",
        "foo.bar",
        R"(<bar />)",
    },
    {
        R"(<settings><foo><bar /></foo></settings>)",
        "foo.bar",
        R"(<bar />)",
    },
    {
        R"(<settings><foo><baz>value</baz></foo></settings>)",
        "foo.bar",
        std::nullopt,
    },
    {
        R"(<settings><foo></foo></settings>)",
        "foo.bar",
        std::nullopt,
    },
    {
        R"(<settings><foo /></settings>)",
        "foo.bar",
        std::nullopt,
    },

    // V2 format
    {
        R"(<settings version="2"><setting id="foo.bar">value</setting></settings>)",
        "foo.bar",
        R"(<setting id="foo.bar">value</setting>)",
    },
    {
        R"(<settings version="2"><setting id="foo.bar"></setting></settings>)",
        "foo.bar",
        R"(<setting id="foo.bar" />)",
    },
    {
        R"(<settings version="2"><setting id="foo.bar" /></settings>)",
        "foo.bar",
        R"(<setting id="foo.bar" />)",
    },
    {
        R"(<settings version="2"><setting id="foo.bar"></setting><setting id="foo.baz"></setting></settings>)",
        "foo.baz",
        R"(<setting id="foo.baz" />)",
    },
    {
        R"(<settings version="2"><setting ab="foo.bar">value</setting></settings>)",
        "foo.bar",
        std::nullopt,
    },

    // Mixed V1+V2: V2 takes priority regardless of document order
    {
        R"(<settings version="2"><setting id="foo.bar">v2</setting><foo><bar>v1</bar></foo></settings>)",
        "foo.bar",
        R"(<setting id="foo.bar">v2</setting>)",
    },
    {
        R"(<settings version="2"><foo><bar>v1</bar></foo><setting id="foo.bar">v2</setting></settings>)",
        "foo.bar",
        R"(<setting id="foo.bar">v2</setting>)",
    },
};

TEST_P(TestLocateSetting, Locate)
{
  const auto& params = GetParam();

  CXBMCTinyXML doc;
  ASSERT_TRUE(doc.Parse(std::string{params.m_document}));

  TiXmlElement* elem = CSettingsManager::LocateSetting(doc.RootElement(), params.m_settingId);

  if (params.m_expectedSerialization.has_value())
  {
    ASSERT_NE(nullptr, elem);
    EXPECT_EQ(params.m_expectedSerialization.value(),
              XMLUtils::NodeStringSerialization(elem, XMLUtils::SerializationFormat::COMPACT));
  }
  else
  {
    EXPECT_EQ(nullptr, elem);
  }
}

INSTANTIATE_TEST_SUITE_P(TestSettingsManager,
                         TestLocateSetting,
                         testing::ValuesIn(LocateSettingTests));

TEST(TestSettingsManager, LocateSettingNull)
{
  TiXmlElement* root = nullptr;
  TiXmlElement* elem = CSettingsManager::LocateSetting(root, "foo.bar");
  EXPECT_EQ(nullptr, elem);

  const std::string document =
      R"(<settings version="2">
           <setting id="foo.bar">v2</setting>
         </settings>)";

  CXBMCTinyXML doc;
  ASSERT_TRUE(doc.Parse(document));

  elem = CSettingsManager::LocateSetting(doc.RootElement(), "");
  EXPECT_EQ(nullptr, elem);
}

namespace
{
template<class TSetting>
class CConcurrentReadCallback : public ISettingCallback
{
public:
  std::shared_ptr<TSetting> m_setting;
  std::atomic<bool> m_readCompleted{false};

  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override
  {
    const auto s = m_setting;
    const auto done = std::make_shared<std::atomic<bool>>(false);

    std::thread(
        [s, done]()
        {
          (void)s->GetValue(); // shared_lock on the setting whose value is being changed
          done->store(true);
        })
        .detach();

    // Bounded, so a regression fails the test rather than hanging it
    for (int i = 0; i < 200 && !done->load(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));

    m_readCompleted.store(done->load());
    return true;
  }
};
} // namespace

// A setting change must not prevent another thread from reading the same setting while the
// OnSettingChanging handler runs. Regression test for xbmc/xbmc#20371 (JSON-RPC deadlock when
// setting videoscreen.blankdisplays).
TEST(TestSettingsManager, ValueIsReadableFromAnotherThreadDuringOnSettingChanging)
{
  const auto setting = std::make_shared<CSettingBool>("test", nullptr);
  CConcurrentReadCallback<CSettingBool> callback;
  callback.m_setting = setting;
  setting->SetCallback(&callback);

  setting->SetValue(true);

  EXPECT_TRUE(callback.m_readCompleted.load())
      << "the setting could not be read from another thread while OnSettingChanging ran - "
         "SetValue held the setting's exclusive lock across the callback (xbmc/xbmc#20371)";
}

namespace
{
// Holds the first change in its callback until released, then rejects it. Later changes,
// including the call that announces the rejected change's revert, are accepted.
class CHoldThenRejectCallback : public ISettingCallback
{
public:
  CEvent m_entered;
  CEvent m_release;

  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override
  {
    if (m_calls++ != 0)
      return true;

    m_entered.Set();
    m_release.Wait(std::chrono::seconds(5));
    return false;
  }

private:
  std::atomic<int> m_calls{0};
};
} // namespace

// A write of the same value made while another change's callbacks run must not be reported as
// done and then lost when that change is rejected.
TEST(TestSettingsManager, AWriteDuringARejectedChangeIsNotLost)
{
  const auto setting = std::make_shared<CSettingInt>("test", nullptr);
  CHoldThenRejectCallback callback;
  setting->SetCallback(&callback);

  std::atomic<bool> firstResult{true};
  std::atomic<bool> secondResult{false};
  std::thread first([&]() { firstResult = setting->SetValue(1); });
  const bool entered{callback.m_entered.Wait(std::chrono::seconds(5))};
  std::thread second([&]() { secondResult = setting->SetValue(1); });

  // Long enough for the second write to finish if it does not wait for the first
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  callback.m_release.Set();
  first.join();
  second.join();

  ASSERT_TRUE(entered);
  EXPECT_FALSE(firstResult);
  EXPECT_TRUE(secondResult);
  EXPECT_EQ(1, setting->GetValue()) << "the second write reported success but did not survive";
}

namespace
{
std::shared_ptr<CSettingList> CreateIntList(const std::vector<int>& defaults)
{
  const auto list =
      std::make_shared<CSettingList>("test", std::make_shared<CSettingInt>("test.definition"));
  SettingList values;
  for (const int value : defaults)
    values.emplace_back(std::make_shared<CSettingInt>("test", -1, value));
  list->SetDefault(values);
  return list;
}
} // namespace

// Another thread can change a list while its values are being read.
TEST(TestSettingsManager, ListValuesStayValidWhenTheListChanges)
{
  const auto list = CreateIntList({1, 2});

  const SettingList& values = list->GetValue();
  ASSERT_TRUE(list->FromString("3"));

  ASSERT_EQ(2u, values.size());
  EXPECT_EQ("1", values[0]->ToString());
  EXPECT_EQ("2", values[1]->ToString());
  EXPECT_EQ("3", list->ToString());
}

TEST(TestSettingsManager, ListIsReadableFromAnotherThreadDuringReset)
{
  const auto list = CreateIntList({1});
  ASSERT_TRUE(list->FromString("2"));
  CConcurrentReadCallback<CSettingList> callback;
  callback.m_setting = list;
  list->SetCallback(&callback);

  list->Reset();

  EXPECT_TRUE(callback.m_readCompleted.load());
  EXPECT_EQ("1", list->ToString());
}
