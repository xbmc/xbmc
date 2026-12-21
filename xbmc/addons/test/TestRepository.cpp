/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "utils/XBMCTinyXML2.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/spdlog.h>

using namespace ADDON;

namespace
{
AddonInfoPtr PlainHttpRepository(const std::string& version)
{
  const std::string xml{R"(<addon id="repository.test.plainhttp" name="Test" version=")" + version +
                        R"(" provider-name="Team Kodi">
  <extension point="xbmc.addon.repository">
    <dir>
      <info>http://example.com/addons.xml</info>
      <checksum>http://example.com/addons.xml.md5</checksum>
      <datadir>http://example.com/</datadir>
    </dir>
  </extension>
  <extension point="xbmc.addon.metadata"><platform>all</platform></extension>
</addon>)"};
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}

//! How many lines logged while building these repositories warn that one uses plain HTTP
long PlainHttpWarnings(const std::vector<AddonInfoPtr>& repositories)
{
  const auto logger{spdlog::get("general")};
  EXPECT_NE(nullptr, logger);
  if (!logger)
  {
    return 0;
  }

  const auto sink{std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(1000)};
  logger->sinks().push_back(sink);
  for (const auto& info : repositories)
  {
    CRepository repository(info);
  }
  logger->sinks().pop_back();

  const auto lines{sink->last_formatted()};
  return std::ranges::count_if(
      lines, [](const std::string& line)
      { return line.find("repository.test.plainhttp uses plain HTTP") != std::string::npos; });
}

namespace fs = std::filesystem;

std::string FileUrl(const fs::path& path)
{
  return path.string();
}

fs::path WriteRepoDir(const fs::path& root, const std::string& name, const std::string& digest)
{
  const fs::path dir = root / name;
  fs::create_directories(dir);

  {
    std::ofstream index(dir / "addons.xml");
    index << "<addons><addon id=\"" << name << ".test\" name=\"" << name
          << "\" version=\"1.0.0\" provider-name=\"Team Kodi\">"
          << "<extension point=\"xbmc.python.module\" library=\"lib.so\"/>"
          << "<extension point=\"kodi.addon.metadata\"><platform>all</platform></extension>"
          << "</addon></addons>";
  }
  {
    std::ofstream sum(dir / "addons.xml.md5", std::ios::binary);
    sum << digest << "\n";
  }
  return dir;
}

std::string DirBody(const fs::path& dir,
                    std::string_view checksumAttrs = "",
                    std::string_view extra = "")
{
  return "<dir><info>" + FileUrl(dir / "addons.xml") + "</info><checksum" +
         std::string{checksumAttrs} + ">" + FileUrl(dir / "addons.xml.md5") +
         "</checksum><datadir>" + FileUrl(dir) + "</datadir>" + std::string{extra} + "</dir>";
}

AddonInfoPtr TwoDirRepository(const std::string& dirA, const std::string& dirB)
{
  const std::string xml{
      R"(<addon id="repository.test.dirdigest" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="xbmc.addon.repository">)" +
      dirA + dirB + R"(
  </extension>
  <extension point="xbmc.addon.metadata"><platform>all</platform></extension>
</addon>)"};
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}

AddonInfoPtr RepositoryWithoutChecksum()
{
  const std::string xml{
      R"(<addon id="repository.test.nochecksum" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="xbmc.addon.repository">
    <dir>
      <info>http://example.com/addons.xml</info>
      <datadir>http://example.com/</datadir>
    </dir>
  </extension>
  <extension point="xbmc.addon.metadata"><platform>all</platform></extension>
</addon>)"};
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}

std::vector<std::string> AddonIds(const std::vector<AddonInfoPtr>& addons)
{
  std::vector<std::string> ids;
  for (const auto& addon : addons)
    ids.push_back(addon->ID());
  return ids;
}

AddonInfoPtr DirGatedRepository(const std::string& dirAttributes, std::string_view extra = "")
{
  const std::string xml{
      R"(<addon id="repository.test.gated" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="xbmc.addon.repository">
    <dir )" +
      dirAttributes +
      R"(>
      <info>http://example.com/addons.xml</info>
      <datadir>http://example.com/</datadir>)" +
      std::string{extra} + R"(    </dir>
  </extension>
  <extension point="xbmc.addon.metadata"><platform>all</platform></extension>
</addon>)"};
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}
} // namespace

TEST(TestRepository, AProblemWithARepositoryIsLoggedOncePerVersion)
{
  // The versions already logged are remembered for the life of the process, so a repeated run
  // needs versions of its own
  static int run{0};
  ++run;
  const auto version1{PlainHttpRepository("1.0." + std::to_string(run))};
  const auto version2{PlainHttpRepository("2.0." + std::to_string(run))};

  EXPECT_EQ(2, PlainHttpWarnings({version1, version1, version2, version2}));
  EXPECT_EQ(0, PlainHttpWarnings({version1, version2}));
}

TEST(TestRepository, FetchIfChangedWithoutChecksumDirectoryReturnsOK)
{
  const AddonInfoPtr repoInfo = RepositoryWithoutChecksum();
  ASSERT_NE(nullptr, repoInfo);
  CRepository repository(repoInfo);

  std::string checksum;
  std::vector<AddonInfoPtr> addons;
  int recheckAfter = 0;
  ASSERT_EQ(CRepository::FetchStatus::OK,
            repository.FetchIfChanged("", checksum, addons, recheckAfter));
  EXPECT_TRUE(checksum.empty());
  EXPECT_TRUE(addons.empty());
  EXPECT_EQ(24 * 60 * 60, recheckAfter);
}

TEST(TestRepository, FetchIfChangedRecoversDirectoryAfterOutage)
{
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("kodi-test-repo-" + std::to_string(stamp));
  fs::remove_all(root);
  ASSERT_TRUE(fs::create_directories(root));

  const fs::path dira = WriteRepoDir(root, "dira", "digestA");
  const fs::path dirb = WriteRepoDir(root, "dirb", "digestB");

  const AddonInfoPtr repoInfo = TwoDirRepository(DirBody(dira), DirBody(dirb));
  ASSERT_NE(nullptr, repoInfo);
  CRepository repository(repoInfo);

  std::string checksum;
  std::vector<AddonInfoPtr> addons;
  int recheckAfter = 0;

  // first check: both directories fetched
  ASSERT_EQ(CRepository::FetchStatus::OK,
            repository.FetchIfChanged("", checksum, addons, recheckAfter));
  ASSERT_EQ("digestA\ndigestB", checksum);
  ASSERT_EQ((std::vector<std::string>{"dira.test", "dirb.test"}), AddonIds(addons));

  // dira becomes unreachable while dirb changes
  fs::remove(dira / "addons.xml.md5");
  {
    std::ofstream sum(dirb / "addons.xml.md5", std::ios::binary);
    sum << "digestB2\n";
  }

  const std::string storedChecksum = checksum;
  checksum.clear();
  addons.clear();
  ASSERT_EQ(CRepository::FetchStatus::OK,
            repository.FetchIfChanged(storedChecksum, checksum, addons, recheckAfter));
  // the stored checksum records an empty digest for the unreachable directory
  ASSERT_EQ("\ndigestB2", checksum);
  ASSERT_EQ((std::vector<std::string>{"dirb.test"}), AddonIds(addons));
  const std::string outageChecksum = checksum;

  // dira responds again, unchanged: its content must be fetched, not skipped
  WriteRepoDir(root, "dira", "digestA");

  checksum.clear();
  addons.clear();
  ASSERT_EQ(CRepository::FetchStatus::OK,
            repository.FetchIfChanged(outageChecksum, checksum, addons, recheckAfter));
  ASSERT_EQ("digestA\ndigestB2", checksum);
  ASSERT_EQ((std::vector<std::string>{"dira.test", "dirb.test"}), AddonIds(addons));

  fs::remove_all(root);
}

TEST(TestRepository, InvalidHashTypeSkipsDirectory)
{
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("kodi-test-repo-" + std::to_string(stamp));
  fs::remove_all(root);
  ASSERT_TRUE(fs::create_directories(root));

  const fs::path dira = WriteRepoDir(root, "dira", "digestA");
  const fs::path dirb = WriteRepoDir(root, "dirb", "digestB");

  // "sha-512" is not a supported digest name and must not take down the repository
  const AddonInfoPtr repoInfo =
      TwoDirRepository(DirBody(dira), DirBody(dirb, "", "<hashes>sha-512</hashes>"));
  ASSERT_NE(nullptr, repoInfo);
  CRepository repository(repoInfo);

  std::string checksum;
  std::vector<AddonInfoPtr> addons;
  int recheckAfter = 0;
  ASSERT_EQ(CRepository::FetchStatus::OK,
            repository.FetchIfChanged("", checksum, addons, recheckAfter));
  ASSERT_EQ("digestA", checksum);
  ASSERT_EQ((std::vector<std::string>{"dira.test"}), AddonIds(addons));

  fs::remove_all(root);
}

TEST(TestRepository, InvalidChecksumVerifySkipsDirectory)
{
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("kodi-test-repo-" + std::to_string(stamp));
  fs::remove_all(root);
  ASSERT_TRUE(fs::create_directories(root));

  const fs::path dira = WriteRepoDir(root, "dira", "digestA");
  const fs::path dirb = WriteRepoDir(root, "dirb", "digestB");

  const AddonInfoPtr repoInfo =
      TwoDirRepository(DirBody(dira), DirBody(dirb, " verify=\"sha-256\""));
  ASSERT_NE(nullptr, repoInfo);
  CRepository repository(repoInfo);

  std::string checksum;
  std::vector<AddonInfoPtr> addons;
  int recheckAfter = 0;
  ASSERT_EQ(CRepository::FetchStatus::OK,
            repository.FetchIfChanged("", checksum, addons, recheckAfter));
  ASSERT_EQ("digestA", checksum);
  ASSERT_EQ((std::vector<std::string>{"dira.test"}), AddonIds(addons));

  fs::remove_all(root);
}

TEST(TestRepository, DirectoriesGatedOutByThisVersionDoNotCount)
{
  // A directory whose version range excludes this Kodi version is not served;
  // a minversion no version can satisfy is never served
  EXPECT_FALSE(CRepository(DirGatedRepository("")).ExcludesThisVersion());
  EXPECT_TRUE(CRepository(DirGatedRepository(R"(minversion="999.0.0")")).ExcludesThisVersion());
  EXPECT_FALSE(
      CRepository(DirGatedRepository("", "<hashes>sha-512</hashes>")).ExcludesThisVersion());

  // A malformed directory alongside a gated-out one must not be reported as version gating
  const AddonInfoPtr mixed = TwoDirRepository(
      R"(<dir minversion="999.0.0"><info>http://example.com/old.xml</info><datadir>http://example.com/</datadir></dir>)",
      R"(<dir><info>http://example.com/addons.xml</info><datadir>http://example.com/</datadir><hashes>sha-512</hashes></dir>)");
  ASSERT_NE(nullptr, mixed);
  EXPECT_FALSE(CRepository(mixed).ExcludesThisVersion());
}
