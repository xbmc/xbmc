/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "pvr/hbbtv/AITParser.h"
#include "utils/Crc32.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace PVR;

namespace
{
using Bytes = std::vector<uint8_t>;

// Builders for the syntax of ETSI TS 102 809, 5.3.4 to 5.3.7.

Bytes Concat(std::initializer_list<Bytes> parts)
{
  Bytes bytes;
  for (const Bytes& part : parts)
    bytes.insert(bytes.end(), part.begin(), part.end());
  return bytes;
}

Bytes Text(const std::string& text)
{
  return Bytes(text.begin(), text.end());
}

// reserved_future_use bits set, then a 12 bit length
Bytes Loop(const Bytes& content)
{
  return Concat({{static_cast<uint8_t>(0xF0 | (content.size() >> 8)),
                  static_cast<uint8_t>(content.size() & 0xFF)},
                 content});
}

Bytes Descriptor(uint8_t tag, const Bytes& body)
{
  return Concat({{tag, static_cast<uint8_t>(body.size())}, body});
}

Bytes ApplicationDescriptor(bool serviceBound,
                            uint8_t visibility,
                            uint8_t priority,
                            const Bytes& transportLabels)
{
  const Bytes profile{0x00, 0x00, 1, 1, 1};
  const auto flags = static_cast<uint8_t>((serviceBound ? 0x80 : 0x00) | (visibility << 5) | 0x1F);
  return Descriptor(
      0x00,
      Concat(
          {{static_cast<uint8_t>(profile.size())}, profile, {flags, priority}, transportLabels}));
}

Bytes NameDescriptor(const Bytes& name)
{
  return Descriptor(0x01, Concat({Text("eng"), {static_cast<uint8_t>(name.size())}, name}));
}

Bytes HttpTransport(uint8_t label, const std::string& urlBase)
{
  // protocol_id, label, URL_base_length, URL_base, URL_extension_count
  return Descriptor(
      0x02,
      Concat({{0x00, 0x03, label, static_cast<uint8_t>(urlBase.size())}, Text(urlBase), {0x00}}));
}

Bytes ObjectCarouselTransport(uint8_t label)
{
  // protocol_id, label, remote_connection 0, component_tag
  return Descriptor(0x02, {0x00, 0x01, label, 0x7F, 0x0A});
}

Bytes LocationDescriptor(const std::string& initialPath)
{
  return Descriptor(0x15, Text(initialPath));
}

Bytes UsageDescriptor(uint8_t usageType)
{
  return Descriptor(0x16, {usageType});
}

Bytes Application(uint32_t organisationId,
                  uint16_t applicationId,
                  uint8_t controlCode,
                  const Bytes& descriptors)
{
  return Concat(
      {{static_cast<uint8_t>(organisationId >> 24), static_cast<uint8_t>(organisationId >> 16),
        static_cast<uint8_t>(organisationId >> 8), static_cast<uint8_t>(organisationId),
        static_cast<uint8_t>(applicationId >> 8), static_cast<uint8_t>(applicationId), controlCode},
       Loop(descriptors)});
}

struct SectionHeader
{
  uint8_t version{0};
  bool currentNext{true};
  uint8_t sectionNumber{0};
  uint8_t lastSectionNumber{0};
};

// A complete section of an HbbTV AIT (application_type 0x0010), CRC_32 included.
Bytes Section(const SectionHeader& header,
              const Bytes& commonDescriptors,
              const Bytes& applications)
{
  constexpr size_t CRC_SIZE = 4;
  const Bytes body = Concat(
      {{0x00, 0x10,
        static_cast<uint8_t>(0xC0 | (header.version << 1) | (header.currentNext ? 0x01 : 0x00)),
        header.sectionNumber, header.lastSectionNumber},
       Loop(commonDescriptors),
       Loop(applications)});
  const size_t sectionLength = body.size() + CRC_SIZE;
  Bytes section = Concat({{0x74, static_cast<uint8_t>(0xB0 | (sectionLength >> 8)),
                           static_cast<uint8_t>(sectionLength & 0xFF)},
                          body});

  Crc32 crc;
  crc.Compute(reinterpret_cast<const char*>(section.data()), section.size());
  const uint32_t value = crc;
  return Concat({section,
                 {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16),
                  static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)}});
}

bool Parse(const Bytes& data, CAITSection& section)
{
  return CAITParser::Parse(data.data(), data.size(), section);
}
} // unnamed namespace

TEST(TestAITParser, ReadsTheSectionHeader)
{
  const Bytes data = Section(
      {.version = 7, .currentNext = false, .sectionNumber = 1, .lastSectionNumber = 2}, {}, {});

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  EXPECT_EQ(section.applicationType, 0x0010);
  EXPECT_EQ(section.version, 7);
  EXPECT_FALSE(section.currentNext);
  EXPECT_EQ(section.sectionNumber, 1);
  EXPECT_EQ(section.lastSectionNumber, 2);
  EXPECT_TRUE(section.applications.empty());
}

TEST(TestAITParser, ReadsAnApplication)
{
  const Bytes data = Section(
      {}, {},
      Application(0x00000011, 0x0042, 0x01,
                  Concat({ApplicationDescriptor(true, 3, 5, {1}), NameDescriptor(Text("News")),
                          HttpTransport(1, "http://hbbtv.example.org/"),
                          LocationDescriptor("app/index.html"), UsageDescriptor(0x01)})));

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  ASSERT_EQ(section.applications.size(), 1U);
  const CPVRHbbTVApplication& app = section.applications.front();
  EXPECT_EQ(app.organisationId, 0x00000011U);
  EXPECT_EQ(app.applicationId, 0x0042);
  EXPECT_EQ(app.controlCode, static_cast<uint8_t>(HbbTVControlCode::AUTOSTART));
  EXPECT_TRUE(app.serviceBound);
  EXPECT_EQ(app.visibility, 3);
  EXPECT_EQ(app.priority, 5);
  EXPECT_EQ(app.usageType, 0x01);
  EXPECT_EQ(app.name, "News");
  EXPECT_EQ(app.url, "http://hbbtv.example.org/app/index.html");
}

TEST(TestAITParser, ReadsEveryApplicationOfTheLoop)
{
  const Bytes data = Section({}, {},
                             Concat({Application(0x11, 1, 0x01, LocationDescriptor("a.html")),
                                     Application(0x11, 2, 0x02, LocationDescriptor("b.html"))}));

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  ASSERT_EQ(section.applications.size(), 2U);
  EXPECT_EQ(section.applications[0].applicationId, 1);
  EXPECT_EQ(section.applications[1].applicationId, 2);
  EXPECT_EQ(section.applications[1].controlCode, static_cast<uint8_t>(HbbTVControlCode::PRESENT));
}

TEST(TestAITParser, TakesTheTransportOfTheCommonLoop)
{
  const Bytes data = Section({}, HttpTransport(1, "http://common.example.org/"),
                             Application(0x11, 1, 0x01,
                                         Concat({ApplicationDescriptor(false, 3, 1, {1}),
                                                 LocationDescriptor("index.html")})));

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  ASSERT_EQ(section.applications.size(), 1U);
  EXPECT_EQ(section.applications.front().url, "http://common.example.org/index.html");
}

TEST(TestAITParser, TakesTheTransportOfTheApplicationsLabel)
{
  const Bytes data = Section({}, {},
                             Application(0x11, 1, 0x01,
                                         Concat({ApplicationDescriptor(false, 3, 1, {2}),
                                                 HttpTransport(1, "http://one.example.org/"),
                                                 HttpTransport(2, "http://two.example.org/"),
                                                 LocationDescriptor("index.html")})));

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  ASSERT_EQ(section.applications.size(), 1U);
  EXPECT_EQ(section.applications.front().url, "http://two.example.org/index.html");
}

TEST(TestAITParser, SkipsTransportsOtherThanHttp)
{
  const Bytes data = Section(
      {}, {},
      Application(0x11, 1, 0x01,
                  Concat({ApplicationDescriptor(false, 3, 1, {1, 2}), ObjectCarouselTransport(1),
                          HttpTransport(2, "http://hbbtv.example.org/"),
                          LocationDescriptor("index.html")})));

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  ASSERT_EQ(section.applications.size(), 1U);
  EXPECT_EQ(section.applications.front().url, "http://hbbtv.example.org/index.html");
}

TEST(TestAITParser, LeavesOutTheCharacterTableOfNames)
{
  // ETSI EN 300 468, annex A: one byte selects ISO/IEC 8859-9, 0x10 and two bytes 8859-2.
  const Bytes data = Section(
      {}, {},
      Concat({Application(0x11, 1, 0x01, NameDescriptor(Concat({{0x05}, Text("Haberler")}))),
              Application(0x11, 2, 0x01,
                          NameDescriptor(Concat({{0x10, 0x00, 0x02}, Text("Zpravy")})))}));

  CAITSection section;
  ASSERT_TRUE(Parse(data, section));
  ASSERT_EQ(section.applications.size(), 2U);
  EXPECT_EQ(section.applications[0].name, "Haberler");
  EXPECT_EQ(section.applications[1].name, "Zpravy");
}

TEST(TestAITParser, AcceptsASectionWithoutItsCrc)
{
  const Bytes data = Section({}, {}, Application(0x11, 1, 0x01, LocationDescriptor("index.html")));

  CAITSection section;
  ASSERT_TRUE(CAITParser::Parse(data.data(), data.size() - 4, section));
  ASSERT_EQ(section.applications.size(), 1U);
  EXPECT_EQ(section.applications.front().url, "index.html");
}

TEST(TestAITParser, RejectsACorruptSection)
{
  Bytes data = Section({}, {}, Application(0x11, 1, 0x01, NameDescriptor(Text("News"))));
  data[data.size() - 6] ^= 0x01;

  CAITSection section;
  EXPECT_FALSE(Parse(data, section));
}

TEST(TestAITParser, RejectsOtherTables)
{
  Bytes data = Section({}, {}, {});
  data[0] = 0x42;

  CAITSection section;
  EXPECT_FALSE(Parse(data, section));
}

TEST(TestAITParser, RejectsDataOfAnotherLength)
{
  Bytes data = Section({}, {}, {});
  data.push_back(0x00);

  CAITSection section;
  EXPECT_FALSE(Parse(data, section));
  EXPECT_FALSE(CAITParser::Parse(data.data(), 8, section));
}

// An XML AIT in the syntax of ETSI TS 102 809, 5.4, with an HbbTV and an HTML5 instance.
constexpr const char* XML_AIT = R"(<?xml version="1.0" encoding="UTF-8"?>
<mhp:ServiceDiscovery xmlns:mhp="urn:dvb:mhp:2009"
                      xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
  <mhp:ApplicationDiscovery DomainName="example.org">
    <mhp:ApplicationList>
      <mhp:Application>
        <mhp:appName Language="eng">News</mhp:appName>
        <mhp:applicationIdentifier>
          <mhp:orgId>17</mhp:orgId>
          <mhp:appId>2</mhp:appId>
        </mhp:applicationIdentifier>
        <mhp:applicationDescriptor>
          <mhp:type><mhp:OtherApp>application/vnd.hbbtv.xhtml+xml</mhp:OtherApp></mhp:type>
          <mhp:controlCode>AUTOSTART</mhp:controlCode>
          <mhp:visibility>NOT_VISIBLE_USERS</mhp:visibility>
          <mhp:serviceBound>false</mhp:serviceBound>
          <mhp:priority>1a</mhp:priority>
          <mhp:version>1</mhp:version>
        </mhp:applicationDescriptor>
        <mhp:applicationUsageDescriptor>
          <mhp:ApplicationUsage>urn:dvb:mhp:2009:digitalText</mhp:ApplicationUsage>
        </mhp:applicationUsageDescriptor>
        <mhp:applicationTransport xsi:type="mhp:HTTPTransportType">
          <mhp:URLBase>https://example.org/</mhp:URLBase>
        </mhp:applicationTransport>
        <mhp:applicationLocation>news/index.html?id=1</mhp:applicationLocation>
      </mhp:Application>
      <mhp:Application>
        <mhp:appName Language="eng">News</mhp:appName>
        <mhp:applicationIdentifier>
          <mhp:orgId>17</mhp:orgId>
          <mhp:appId>3</mhp:appId>
        </mhp:applicationIdentifier>
        <mhp:applicationDescriptor>
          <mhp:type><mhp:OtherApp>text/html</mhp:OtherApp></mhp:type>
          <mhp:controlCode>PRESENT</mhp:controlCode>
          <mhp:priority>1</mhp:priority>
          <mhp:version>1</mhp:version>
        </mhp:applicationDescriptor>
        <mhp:applicationTransport xsi:type="mhp:HTTPTransportType">
          <mhp:URLBase>https://example.org/</mhp:URLBase>
        </mhp:applicationTransport>
        <mhp:applicationLocation>web/</mhp:applicationLocation>
      </mhp:Application>
    </mhp:ApplicationList>
  </mhp:ApplicationDiscovery>
</mhp:ServiceDiscovery>
)";

TEST(TestAITParser, ParsesXmlAit)
{
  CAITSection section;
  ASSERT_TRUE(CAITParser::ParseXML(XML_AIT, section));
  EXPECT_EQ(section.applicationType, 0x0010);
  ASSERT_EQ(section.applications.size(), 1u);

  const CPVRHbbTVApplication& app = section.applications[0];
  EXPECT_EQ(app.organisationId, 17u);
  EXPECT_EQ(app.applicationId, 2u);
  EXPECT_EQ(app.controlCode, static_cast<uint8_t>(HbbTVControlCode::AUTOSTART));
  EXPECT_EQ(app.visibility, 0x01);
  EXPECT_FALSE(app.serviceBound);
  EXPECT_EQ(app.priority, 0x1a);
  EXPECT_EQ(app.usageType, 0x01);
  EXPECT_EQ(app.name, "News");
  EXPECT_EQ(app.url, "https://example.org/news/index.html?id=1");
}

TEST(TestAITParser, TakesXmlAitDefaultsWithoutPrefix)
{
  constexpr const char* xml = R"(<ServiceDiscovery
    xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
  <ApplicationDiscovery DomainName="example.org">
    <ApplicationList>
      <Application>
        <appName>Text</appName>
        <applicationIdentifier><orgId>4096</orgId><appId>1</appId></applicationIdentifier>
        <applicationDescriptor>
          <type><OtherApp>application/vnd.hbbtv.xhtml+xml</OtherApp></type>
          <controlCode>PRESENT</controlCode>
          <priority>2</priority>
          <version>1</version>
        </applicationDescriptor>
        <applicationTransport xsi:type="HTTPTransportType">
          <URLBase>http://example.org/text/</URLBase>
        </applicationTransport>
        <applicationLocation>index.html</applicationLocation>
      </Application>
    </ApplicationList>
  </ApplicationDiscovery>
</ServiceDiscovery>)";

  CAITSection section;
  ASSERT_TRUE(CAITParser::ParseXML(xml, section));
  ASSERT_EQ(section.applications.size(), 1u);

  const CPVRHbbTVApplication& app = section.applications[0];
  EXPECT_EQ(app.organisationId, 4096u);
  EXPECT_EQ(app.controlCode, static_cast<uint8_t>(HbbTVControlCode::PRESENT));
  EXPECT_EQ(app.visibility, 0x03);
  EXPECT_TRUE(app.serviceBound);
  EXPECT_EQ(app.usageType, 0x00);
  EXPECT_EQ(app.url, "http://example.org/text/index.html");
}

TEST(TestAITParser, RejectsOtherXml)
{
  CAITSection section;
  EXPECT_FALSE(CAITParser::ParseXML("<html><body/></html>", section));
  EXPECT_FALSE(CAITParser::ParseXML("<mhp:ServiceDiscovery", section));
}
