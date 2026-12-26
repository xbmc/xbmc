# Copyright (C) 2026 Team Kodi
# This file is part of Kodi - https://kodi.tv
#
# SPDX-License-Identifier: GPL-2.0-or-later
# See LICENSES/README.md for more information.

import fcntl
import os
import pathlib
import re
import time

import pytest
import requests
from appium import webdriver
from appium.options.android import UiAutomator2Options
from appium.options.ios import XCUITestOptions
from appium.webdriver.common.appiumby import AppiumBy

from fetch_nightly import fetch

HUB = "https://hub-cloud.browserstack.com/wd/hub"
UPLOAD = "https://api-cloud.browserstack.com/app-automate/upload"
# Oldest to newest supported OS per platform, plus one tablet each.
DEVICES = [
    ("android", "Samsung Galaxy S20", "10.0"),
    ("android", "Motorola Moto G71 5G", "11.0"),
    ("android", "Samsung Galaxy Tab S9", "13.0"),
    ("android", "Google Pixel 8", "14.0"),
    ("android", "Google Pixel 11", "17.0"),
    ("ios", "iPhone SE 2022", "15"),
    ("ios", "iPad 10th", "16"),
    ("ios", "iPhone 15", "17"),
    ("ios", "iPhone 16", "18"),
    ("ios", "iPhone 16 Pro Max", "27"),
]


def _auth():
    return os.environ["BROWSERSTACK_USERNAME"], os.environ["BROWSERSTACK_ACCESS_KEY"]


class AndroidRemote:
    """D-pad key codes for input, logcat for assertions."""

    PKG = "org.xbmc.kodi"
    KEYCODES = {"up": 19, "down": 20, "left": 21, "right": 22, "select": 23, "back": 4}
    smoke_keys = ("down", "down", "right", "back", "up")
    log_type = "logcat"

    def __init__(self, driver):
        self.driver = driver
        self.log = []

    @staticmethod
    def options():
        opts = UiAutomator2Options()
        opts.auto_grant_permissions = True
        return opts

    def press(self, name):
        self.driver.press_keycode(self.KEYCODES[name])

    def poll_log(self):
        # get_log drains the buffer, so keep everything seen so far
        self.log += [e["message"] for e in self.driver.get_log(self.log_type)]
        return self.log

    def wait_for_log(self, needle, timeout=90):
        end = time.time() + timeout
        while time.time() < end:
            if any(needle in line for line in self.poll_log()):
                return True
            time.sleep(3)
        return False

    def running(self):
        return self.driver.current_package == self.PKG

    def crashed(self):
        return [
            line
            for line in self.poll_log()
            if self.PKG in line
            and ("FATAL EXCEPTION" in line or "Fatal signal" in line or ">>> " + self.PKG in line)
        ]

    def open_url(self, url, mime_type):
        self.driver.execute_script(
            "mobile: startActivity",
            {"package": self.PKG, "action": "android.intent.action.VIEW", "uri": url, "mimeType": mime_type},
        )

    def first_run(self, timeout=180):
        """Click through Kodi's first-run permission prompts until Main is up.

        Splash shows info dialogs, the system "all files access" toggle
        (Android 11+) and runtime permission prompts before starting Main.
        """
        driver = self.driver
        end = time.time() + timeout
        while time.time() < end:
            pkg, activity = driver.current_package, driver.current_activity
            if pkg == self.PKG and activity.endswith(".Main"):
                return
            if pkg == self.PKG:
                hits = driver.find_elements(AppiumBy.XPATH, '//android.widget.Button[@text="Continue"]')
            elif pkg == "com.android.settings":
                # Leave only once the toggle is on; backing out early makes Kodi exit
                hits = driver.find_elements(AppiumBy.XPATH, '//*[@checkable="true" and @checked="false"]')
                if not hits and driver.find_elements(AppiumBy.XPATH, '//*[@checkable="true" and @checked="true"]'):
                    driver.press_keycode(self.KEYCODES["back"])
            elif "launcher" in pkg:
                hits = []
                driver.activate_app(self.PKG)
            else:
                hits = driver.find_elements(AppiumBy.XPATH, '//*[contains(@resource-id, "permission_allow")]')
            if hits:
                hits[0].click()
            time.sleep(2)
        raise RuntimeError(f"Kodi did not reach Main: {driver.current_package}/{driver.current_activity}")


class IosRemote(AndroidRemote):
    """Swipes for input, syslog for assertions.

    Only warnings and errors from Kodi's log reach the device syslog, and
    the app has no way to be handed a URL, so there is no open_url here.
    """

    PKG = "org.xbmc.kodi-ios"
    smoke_keys = ("down", "down", "right", "up")
    log_type = "syslog"
    open_url = None

    @staticmethod
    def options():
        opts = XCUITestOptions()
        opts.set_capability("appium:autoAcceptAlerts", True)
        return opts

    def press(self, name):
        self.driver.execute_script("mobile: swipe", {"direction": name})

    def running(self):
        # 4 is "running in foreground"
        return self.driver.execute_script("mobile: queryAppState", {"bundleId": self.PKG}) == 4

    def crashed(self):
        return [e["message"] for e in self.driver.get_log("crashlog")]

    def first_run(self, timeout=90):
        if not self.wait_for_log("[XBMCController resumeAnimation]", timeout):
            raise RuntimeError("Kodi did not start rendering")


REMOTES = {"android": AndroidRemote, "ios": IosRemote}


def _app_url(platform):
    override = os.environ.get(f"BSTACK_APP_{platform.upper()}")
    if override:
        return override
    # Workers share one download and one upload per build
    with open(f".{platform}.lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        app = fetch(platform)
        cache = app.with_suffix(".app_url")
        if not cache.exists():
            with open(app, "rb") as f:
                r = requests.post(UPLOAD, auth=_auth(), files={"file": f}, timeout=1800)
            r.raise_for_status()
            cache.write_text(r.json()["app_url"])
        return cache.read_text().strip()


def pytest_configure(config):
    config.addinivalue_line("markers", "platforms(*names): run only on these platforms")


def pytest_generate_tests(metafunc):
    if "device" not in metafunc.fixturenames:
        return
    devices = DEVICES
    if os.environ.get("DEVICE"):
        devices = [(os.environ["PLATFORM"], os.environ["DEVICE"], os.environ["OS_VERSION"])]
    marker = metafunc.definition.get_closest_marker("platforms")
    if marker:
        devices = [d for d in devices if d[0] in marker.args]
    metafunc.parametrize("device", devices, ids=[f"{d} ({v})" for _, d, v in devices])


@pytest.fixture
def kodi(device, request):
    platform, name, version = device
    user, key = _auth()
    opts = REMOTES[platform].options()
    opts.app = _app_url(platform)
    opts.set_capability(
        "bstack:options",
        {
            "userName": user,
            "accessKey": key,
            "deviceName": name,
            "osVersion": version,
            "projectName": "kodi",
            "buildName": os.environ.get("BUILD", "local"),
            "sessionName": request.node.name,
            "deviceLogs": True,
            "appiumVersion": os.environ.get("APPIUM_VERSION", "2.12.1"),
        },
    )
    driver = webdriver.Remote(HUB, options=opts)
    remote = REMOTES[platform](driver)
    try:
        remote.first_run()
    except Exception:
        driver.quit()
        raise
    yield remote
    out = pathlib.Path("artifacts")
    out.mkdir(exist_ok=True)
    stem = re.sub(r"[^\w.-]+", "_", request.node.name).strip("_")
    driver.save_screenshot(str(out / f"{stem}.png"))
    (out / f"{stem}.log").write_text("\n".join(remote.poll_log()))
    status = "failed" if getattr(request.node, "failed", False) else "passed"
    driver.execute_script(
        'browserstack_executor: {"action": "setSessionStatus", "arguments": {"status": "%s"}}' % status
    )
    driver.quit()


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item):
    outcome = yield
    if outcome.get_result().when == "call" and outcome.get_result().failed:
        item.failed = True
