/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "cores/WebPlayer/IWebHost.h"
#include "cores/WebPlayer/WebClientManager.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "language/LanguageLoader.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/lib/Setting.h"
#include "utils/StringUtils.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace KODI::WEB;

namespace
{

constexpr const char* PROFILE = "manager-test";
constexpr const char* URL = "https://example.invalid/app";
constexpr const char* CDM_ADDON = "special://home/addons/inputstream.adaptive/";

class CFakeHost : public IWebHost
{
public:
  bool Start(IWebHostObserver&, const WebOutputMode&) override { return true; }
  void Stop() override {}
  bool HasCapability(WebCapability capability) const override
  {
    return capability == WebCapability::VIEW_FRAMES && showsFrames;
  }
  bool IsValidName(const std::string&) const override { return true; }
  void StartEngine(const std::string& cdm) override
  {
    ++startEngine;
    startEngineCdm.push_back(cdm);
  }
  void StopEngine() override { ++stopEngine; }
  bool EngineOutdated() const override { return outdated; }
  void WantView(const std::string& profile, const std::string&) override
  {
    wanted.push_back(profile);
  }
  void CloseView(const std::string&) override {}
  void ClearProfile(const std::string& profile) override { cleared.push_back(profile); }
  void SetUserAgent(const std::string&, const std::string&) override {}
  void SetViewport(const std::string&, uint32_t, uint32_t) override {}
  void SetSoftwareVideoDecoding(const std::string&, bool) override {}
  bool AddUserScript(const std::string&, const std::string& name, const std::string&) override
  {
    scripts.push_back(name);
    return opensScripts;
  }
  bool AddContentFilter(const std::string&, const std::string& name, const std::string&) override
  {
    filters.push_back(name);
    return opensFilters;
  }
  void AddContentFilterList(const std::string&, const std::string&) override {}
  void SetContentFilterList(const std::string&, const std::string&) override {}
  void SetLayoutDirection(bool) override {}
  void LoadUrl(const std::string&, const std::string& url) override { loaded.push_back(url); }
  void Navigate(const std::string&, WebNavigation) override {}
  void SetActive(const std::string&, bool) override {}
  void SetOutputMode(const WebOutputMode&) override {}
  void FrameDone() override {}
  CVideoBuffer* ShareFrame(CVideoBuffer*) override { return nullptr; }
  void Key(const XBMC_keysym&, bool) override {}
  void PointerMotion(int32_t, int32_t) override {}
  void PointerButton(KODI::MOUSE::BUTTON_ID, bool) override {}
  void PointerAxis(int32_t) override {}
  void PointerScroll(int32_t, int32_t, int32_t) override {}
  void PointerLeave() override {}
  void TouchDown(int32_t, int32_t, int32_t) override {}
  void TouchMotion(int32_t, int32_t, int32_t) override {}
  void TouchUp(int32_t) override {}
  void TouchFrame() override {}
  void TouchCancel() override {}
  void TextInputCommit(const std::string&) override {}
  void SetVideoObserver(IWebVideoObserver*) override {}
  void DeclineVideo() override {}
  std::shared_ptr<IWebPresenter> CreatePresenter() override { return nullptr; }

  bool showsFrames{true};
  bool outdated{false};
  bool opensScripts{true};
  bool opensFilters{true};
  int startEngine{0};
  int stopEngine{0};
  std::vector<std::string> startEngineCdm;
  std::vector<std::string> scripts;
  std::vector<std::string> filters;
  std::vector<std::string> wanted;
  std::vector<std::string> loaded;
  std::vector<std::string> cleared;
};

// loads its page into the view it is handed, as CWebPlayer does
class CFakePlayer : public IWebViewObserver
{
public:
  explicit CFakePlayer(CWebClientManager& manager) : m_manager(manager) {}

  void OnWebViewAvailable(const std::string& profile) override
  {
    ++available;
    m_manager.LoadUrl(profile, URL);
  }
  void OnWebViewUnavailable(const std::string&, const std::string& message) override
  {
    ++unavailable;
    unavailableMessage = message;
  }
  void OnWebViewGone(const std::string&) override { ++gone; }
  void OnWebViewFrame(const std::string&, CVideoBuffer*) override {}
  void OnWebViewUnmapped(const std::string&) override {}
  void OnWebViewUrl(const std::string&, const std::string&) override {}
  void OnWebViewTitle(const std::string&, const std::string&) override {}
  void OnWebViewProgress(const std::string&, uint32_t) override {}
  void OnWebViewNavigationState(const std::string&, bool, bool) override {}
  void OnWebViewError(const std::string&, WebViewError code, const std::string& message) override
  {
    errors.push_back(code);
    errorMessage = message;
  }
  void OnWebViewExit(const std::string&) override {}
  void OnWebViewMediaState(const std::string&, bool, bool, bool) override {}
  void OnWebAppUninstalled(const std::string&) override {}

  int available{0};
  int unavailable{0};
  int gone{0};
  std::string unavailableMessage;
  std::vector<WebViewError> errors;
  std::string errorMessage;

private:
  CWebClientManager& m_manager;
};

class ToastQueue : public CGUIDialogKaiToast
{
public:
  static TOASTQUEUE TakeNotifications()
  {
    std::unique_lock lock(m_critical);
    TOASTQUEUE notifications;
    notifications.swap(m_notifications);
    return notifications;
  }
};

} // unnamed namespace

class TestWebClientManager : public testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_TRUE(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Load(
        KODI::LANGUAGE::CLanguageLoader::GetLanguagePath(), "resource.language.en_gb"));
    ToastQueue::TakeNotifications();
    m_root = CSpecialProtocol::TranslatePath(std::string("special://profile/webprofiles/") +
                                             PROFILE + "/");
    std::filesystem::create_directories(m_root + "scripts");
    std::filesystem::create_directories(m_root + "filters");
    std::ofstream(m_root + "scripts/inject.js") << "window.injected = true;\n";
    std::ofstream(m_root + "filters/block.txt") << "||ads.example^\n";

    auto host = std::make_unique<CFakeHost>();
    m_host = host.get();
    ASSERT_TRUE(m_manager.StartHost(std::move(host), WebOutputMode{}));
  }

  void TearDown() override
  {
    m_manager.ReleaseView(m_player);
    m_manager.Stop();
    chmod((m_root + "filters").c_str(), S_IRWXU);
    std::filesystem::remove_all(m_root);
    const std::string addon = CSpecialProtocol::TranslatePath(CDM_ADDON);
    if (std::filesystem::exists(addon))
    {
      std::filesystem::remove_all(addon);
      CServiceBroker::GetAddonMgr().FindAddons();
    }
    ToastQueue::TakeNotifications();
    CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Clear();
  }

  // the test plays the host thread: the engine comes up and creates the view
  void OpenView()
  {
    ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
    m_manager.OnEngineReady();
    m_manager.OnViewCreated(PROFILE);
  }

  void ExpectViewRefusedFor(const std::string& file)
  {
    EXPECT_EQ(m_player.available, 0);
    EXPECT_TRUE(m_host->loaded.empty());
    ASSERT_EQ(m_player.errors.size(), 1U);
    EXPECT_EQ(m_player.errors.front(), WebViewError::CONFIG_FAILED);
    EXPECT_NE(m_player.errorMessage.find(file), std::string::npos) << m_player.errorMessage;
    const auto notifications = ToastQueue::TakeNotifications();
    ASSERT_EQ(notifications.size(), 1U);
    EXPECT_EQ(notifications.front().description, m_player.errorMessage);
  }

  void InstallCdm()
  {
    m_cdmDir = m_root + "cdm/";
    std::filesystem::create_directories(m_cdmDir);
    std::ofstream(m_cdmDir + "libwidevinecdm.so") << "the widevine CDM";

    const std::string addon = CSpecialProtocol::TranslatePath(CDM_ADDON);
    std::filesystem::remove_all(addon);
    std::filesystem::create_directories(addon + "resources");
    std::ofstream(addon + "addon.xml") << R"(<addon id="inputstream.adaptive" name="Adaptive"
      version="21.0.0" provider-name="test">
  <extension point="kodi.inputstream" library="libinputstream.adaptive.so"/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>)";
    std::ofstream(addon + "resources/settings.xml") << R"(<settings version="1">
  <section id="adaptive">
    <category id="adaptive">
      <group id="1">
        <setting id="DECRYPTERPATH" type="string">
          <default></default>
          <control type="edit" format="string"/>
        </setting>
      </group>
    </category>
  </section>
</settings>)";
    const std::string profile =
        CSpecialProtocol::TranslatePath("special://profile/addon_data/inputstream.adaptive/");
    std::filesystem::create_directories(profile);
    std::ofstream(profile + "settings.xml")
        << "<settings version=\"1\">\n"
        << "  <setting id=\"DECRYPTERPATH\">" << m_cdmDir << "</setting>\n"
        << "</settings>\n";

    CServiceBroker::GetAddonMgr().FindAddons();
  }

  std::string m_root;
  std::string m_cdmDir;
  CWebClientManager m_manager;
  CFakeHost* m_host{nullptr};
  CFakePlayer m_player{m_manager};
};

TEST_F(TestWebClientManager, AViewWithItsFilesIsHandedOut)
{
  OpenView();

  EXPECT_EQ(m_host->scripts, std::vector<std::string>{"inject.js"});
  EXPECT_EQ(m_host->filters, std::vector<std::string>{"block.txt"});
  EXPECT_EQ(m_player.available, 1);
  EXPECT_EQ(m_host->loaded, std::vector<std::string>{URL});
  EXPECT_TRUE(m_player.errors.empty());
  EXPECT_TRUE(ToastQueue::TakeNotifications().empty());
}

TEST_F(TestWebClientManager, AProfileWithoutFilesIsHandedOut)
{
  std::filesystem::remove_all(m_root + "filters");
  std::filesystem::remove(m_root + "scripts/inject.js");

  OpenView();

  EXPECT_TRUE(m_host->scripts.empty());
  EXPECT_TRUE(m_host->filters.empty());
  EXPECT_EQ(m_player.available, 1);
  EXPECT_TRUE(m_player.errors.empty());
}

TEST_F(TestWebClientManager, AScriptTheHostCannotOpenRefusesTheView)
{
  m_host->opensScripts = false;

  OpenView();

  ExpectViewRefusedFor("inject.js");
}

TEST_F(TestWebClientManager, AFilterTheHostCannotOpenRefusesTheView)
{
  m_host->opensFilters = false;

  OpenView();

  ExpectViewRefusedFor("block.txt");
}

TEST_F(TestWebClientManager, ADirectoryThatCannotBeListedRefusesTheView)
{
  if (geteuid() == 0)
    GTEST_SKIP() << "root lists a directory of mode 000";
  ASSERT_EQ(chmod((m_root + "filters").c_str(), 0), 0);

  OpenView();

  EXPECT_TRUE(m_host->filters.empty());
  ExpectViewRefusedFor("filters");
}

TEST(TestWebClientManagerHost, AHostThatShowsNoFramesIsNotRun)
{
  CWebClientManager manager;
  auto host = std::make_unique<CFakeHost>();
  host->showsFrames = false;

  EXPECT_FALSE(manager.StartHost(std::move(host), WebOutputMode{}));
  EXPECT_FALSE(manager.IsEnabled());
}

// has a web app uninstalled on another thread while it stops
class CStoppingHost : public CFakeHost
{
public:
  explicit CStoppingHost(CWebClientManager& manager) : m_manager(manager) {}

  void Stop() override
  {
    m_stopping = true;
    std::thread uninstall([this] { m_manager.OnWebAppUninstalled(PROFILE, true); });
    uninstall.join();
  }

  void ClearProfile(const std::string& profile) override
  {
    if (m_stopping)
      ++clearedWhileStopping;
    CFakeHost::ClearProfile(profile);
  }

  static inline int clearedWhileStopping{0};

private:
  CWebClientManager& m_manager;
  bool m_stopping{false};
};

TEST(TestWebClientManagerHost, AnUninstallWhileTheHostStopsClearsOnTheNextStart)
{
  CWebClientManager manager;
  CStoppingHost::clearedWhileStopping = 0;
  ASSERT_TRUE(manager.StartHost(std::make_unique<CStoppingHost>(manager), WebOutputMode{}));

  manager.Stop();

  EXPECT_EQ(CStoppingHost::clearedWhileStopping, 0);
  auto host = std::make_unique<CFakeHost>();
  CFakeHost* next = host.get();
  ASSERT_TRUE(manager.StartHost(std::move(host), WebOutputMode{}));
  EXPECT_EQ(next->cleared, std::vector<std::string>{PROFILE});
  manager.OnProfileCleared(PROFILE);
}

TEST(TestWebClientManagerHost, AnUninstallWithoutAHostClearsOnTheNextStart)
{
  CWebClientManager manager;
  manager.OnWebAppUninstalled(PROFILE, true);

  auto host = std::make_unique<CFakeHost>();
  CFakeHost* started = host.get();
  ASSERT_TRUE(manager.StartHost(std::move(host), WebOutputMode{}));

  EXPECT_EQ(started->cleared, std::vector<std::string>{PROFILE});
  manager.OnProfileCleared(PROFILE);
}

TEST(TestWebClientManagerHost, AClearedProfileIsNotClearedAgain)
{
  CWebClientManager manager;
  auto host = std::make_unique<CFakeHost>();
  CFakeHost* first = host.get();
  ASSERT_TRUE(manager.StartHost(std::move(host), WebOutputMode{}));
  manager.OnWebAppUninstalled(PROFILE, true);
  EXPECT_EQ(first->cleared, std::vector<std::string>{PROFILE});
  manager.OnProfileCleared(PROFILE);
  manager.Stop();

  host = std::make_unique<CFakeHost>();
  CFakeHost* second = host.get();
  ASSERT_TRUE(manager.StartHost(std::move(host), WebOutputMode{}));

  EXPECT_TRUE(second->cleared.empty());
}

// tears its view down when it stops
class CViewDroppingHost : public CFakeHost
{
public:
  explicit CViewDroppingHost(CWebClientManager& manager) : m_manager(manager) {}

  void Stop() override { m_manager.OnViewDestroyed(PROFILE); }

private:
  CWebClientManager& m_manager;
};

TEST_F(TestWebClientManager, AHostStoppedUnderAnOpenViewQueuesNoNotification)
{
  m_manager.Stop();
  auto host = std::make_unique<CViewDroppingHost>(m_manager);
  m_host = host.get();
  ASSERT_TRUE(m_manager.StartHost(std::move(host), WebOutputMode{}));
  OpenView();

  m_manager.Stop();

  EXPECT_EQ(m_player.gone, 1);
  EXPECT_TRUE(ToastQueue::TakeNotifications().empty());
}

TEST_F(TestWebClientManager, AHostStoppedDuringARestartLeavesNoRestartBehind)
{
  OpenView();
  m_manager.ReleaseView(m_player);
  m_host->outdated = true;
  m_manager.OnSettingChanged(
      std::make_shared<CSettingBool>(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER));
  m_manager.Stop();

  auto host = std::make_unique<CFakeHost>();
  m_host = host.get();
  ASSERT_TRUE(m_manager.StartHost(std::move(host), WebOutputMode{}));
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));

  EXPECT_EQ(m_host->startEngine, 1);
  m_manager.ReleaseView(m_player);
}

TEST_F(TestWebClientManager, AnEngineExitWithoutAViewEndsTheRequest)
{
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
  m_manager.OnEngineReady();

  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_player.unavailable, 1);
  EXPECT_EQ(m_player.gone, 0);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().caption,
            StringUtils::Format(localizeStrings.Get(13329), PROFILE));
  EXPECT_EQ(notifications.front().description, localizeStrings.Get(40275));
}

TEST_F(TestWebClientManager, AnEngineExitWhileStartingEndsTheRequest)
{
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));

  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_player.unavailable, 1);
  EXPECT_EQ(m_player.gone, 0);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().description, localizeStrings.Get(40274));
}

TEST_F(TestWebClientManager, AnEngineThatCouldNotBeStartedEndsTheRequest)
{
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));

  m_manager.OnEngineExited(false, "the command is missing");

  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_player.unavailable, 1);
  EXPECT_EQ(m_player.gone, 0);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().description, localizeStrings.Get(40274));
}

TEST_F(TestWebClientManager, TheNextRequestStartsTheEngineAgain)
{
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
  m_manager.OnEngineReady();
  m_manager.OnEngineExited(true, "exited with status 1");
  m_manager.ReleaseView(m_player);

  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
  EXPECT_EQ(m_host->startEngine, 2);

  m_manager.OnEngineReady();
  EXPECT_EQ(m_host->wanted, (std::vector<std::string>{PROFILE, PROFILE}));

  m_manager.OnViewCreated(PROFILE);
  EXPECT_EQ(m_player.available, 1);
}

TEST_F(TestWebClientManager, AnEngineExitWithAViewSendsGoneOnce)
{
  OpenView();
  ASSERT_EQ(m_player.available, 1);

  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(m_player.gone, 1);
  EXPECT_EQ(m_player.unavailable, 0);
  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().caption, PROFILE);
  EXPECT_EQ(notifications.front().description, localizeStrings.Get(40275));
}

TEST_F(TestWebClientManager, AViewDestroyedBeforeTheExitIsToldOnce)
{
  OpenView();
  ASSERT_EQ(m_player.available, 1);

  m_manager.OnViewDestroyed(PROFILE);
  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(m_player.gone, 1);
  EXPECT_EQ(m_player.unavailable, 0);
  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().description, localizeStrings.Get(40275));
}

TEST_F(TestWebClientManager, AReleasedRequestIsNotToldOfTheExit)
{
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
  m_manager.OnEngineReady();
  m_manager.ReleaseView(m_player);

  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(m_player.unavailable, 0);
  EXPECT_EQ(m_player.gone, 0);
  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_TRUE(ToastQueue::TakeNotifications().empty());
}

TEST_F(TestWebClientManager, ASuccessorRequestIsToldOnceOnTheExit)
{
  OpenView();
  ASSERT_EQ(m_player.available, 1);
  m_manager.ReleaseView(m_player);
  CFakePlayer second(m_manager);
  ASSERT_TRUE(m_manager.RequestView(PROFILE, second));

  m_manager.OnViewDestroyed(PROFILE);
  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(second.unavailable, 1);
  EXPECT_EQ(second.gone, 0);
  EXPECT_EQ(m_player.unavailable, 0);
  EXPECT_EQ(m_player.gone, 0);
  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().description, localizeStrings.Get(40275));
  m_manager.ReleaseView(second);
}

TEST_F(TestWebClientManager, AViewTheEngineRefusesIsToldOnce)
{
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
  m_manager.OnEngineReady();

  m_manager.OnViewUnavailable(PROFILE, "the uplink cannot be bound");

  EXPECT_EQ(m_player.unavailable, 1);
  EXPECT_EQ(m_player.unavailableMessage, "the uplink cannot be bound");
  EXPECT_EQ(m_player.gone, 0);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto notifications = ToastQueue::TakeNotifications();
  ASSERT_EQ(notifications.size(), 1U);
  EXPECT_EQ(notifications.front().description,
            StringUtils::Format(localizeStrings.Get(40276), "the uplink cannot be bound"));

  m_manager.OnEngineExited(true, "exited with status 1");

  EXPECT_EQ(m_player.unavailable, 1);
  EXPECT_EQ(m_player.gone, 0);
  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_manager.GetState(), CWebClientManager::State::FAILED);
  EXPECT_TRUE(ToastQueue::TakeNotifications().empty());
}

TEST_F(TestWebClientManager, AReplacedCdmLibraryRestartsTheClient)
{
  InstallCdm();

  OpenView();
  EXPECT_EQ(m_host->startEngine, 1);
  EXPECT_EQ(m_host->startEngineCdm, std::vector<std::string>{m_cdmDir});

  std::ofstream(m_cdmDir + "libwidevinecdm.so") << "an updated widevine CDM";

  m_manager.UseCdm();

  EXPECT_EQ(m_host->stopEngine, 1);

  m_manager.OnEngineExited(true, "exited with status 1");
  ASSERT_TRUE(m_manager.RequestView(PROFILE, m_player));
  EXPECT_EQ(m_host->startEngine, 2);

  m_manager.OnEngineReady();
  m_manager.OnViewCreated(PROFILE);
  EXPECT_EQ(m_player.available, 2);
}
