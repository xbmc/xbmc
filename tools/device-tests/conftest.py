# Copyright (C) 2026 Team Kodi
# This file is part of Kodi - https://kodi.tv
#
# SPDX-License-Identifier: GPL-2.0-or-later
# See LICENSES/README.md for more information.

import os
import pathlib
import re
import time

import pytest
import requests
from appium import webdriver
from appium.options.android import UiAutomator2Options
from appium.webdriver.common.appiumby import AppiumBy

from fetch_nightly import fetch

PKG = "org.xbmc.kodi"
HUB = "https://hub-cloud.browserstack.com/wd/hub"
UPLOAD = "https://api-cloud.browserstack.com/app-automate/upload"
# Oldest to newest supported Android, plus one tablet.
DEVICES = [
    ("Samsung Galaxy S20", "10.0"),
    ("Motorola Moto G71 5G", "11.0"),
    ("Samsung Galaxy Tab S9", "13.0"),
    ("Google Pixel 8", "14.0"),
    ("Google Pixel 11", "17.0"),
]
KEYCODES = {"up": 19, "down": 20, "left": 21, "right": 22, "select": 23, "back": 4}


def _auth():
    return os.environ["BROWSERSTACK_USERNAME"], os.environ["BROWSERSTACK_ACCESS_KEY"]


class AndroidRemote:
    """Platform adapter: D-pad input and device log access."""

    def __init__(self, driver):
        self.driver = driver
        self.log = []

    def press(self, name):
        self.driver.press_keycode(KEYCODES[name])

    def poll_log(self):
        # get_log drains the buffer, so keep everything seen so far
        self.log += [e["message"] for e in self.driver.get_log("logcat")]
        return self.log

    def wait_for_log(self, needle, timeout=90):
        end = time.time() + timeout
        while time.time() < end:
            if any(needle in line for line in self.poll_log()):
                return True
            time.sleep(3)
        return False

    def foreground(self):
        return self.driver.current_package

    def crashed(self):
        return [
            line
            for line in self.poll_log()
            if PKG in line and ("FATAL EXCEPTION" in line or "Fatal signal" in line or ">>> " + PKG in line)
        ]


def _first_run(driver, timeout=180):
    """Click through Kodi's first-run permission prompts until Main is up.

    Splash shows info dialogs, the system "all files access" toggle
    (Android 11+) and runtime permission prompts before starting Main.
    """
    end = time.time() + timeout
    while time.time() < end:
        pkg, activity = driver.current_package, driver.current_activity
        if pkg == PKG and activity.endswith(".Main"):
            return
        if pkg == PKG:
            hits = driver.find_elements(AppiumBy.XPATH, '//android.widget.Button[@text="Continue"]')
        elif pkg == "com.android.settings":
            # Leave only once the toggle is on; backing out early makes Kodi exit
            hits = driver.find_elements(AppiumBy.XPATH, '//*[@checkable="true" and @checked="false"]')
            if not hits and driver.find_elements(AppiumBy.XPATH, '//*[@checkable="true" and @checked="true"]'):
                driver.press_keycode(KEYCODES["back"])
        elif "launcher" in pkg:
            hits = []
            driver.activate_app(PKG)
        else:
            hits = driver.find_elements(AppiumBy.XPATH, '//*[contains(@resource-id, "permission_allow")]')
        if hits:
            hits[0].click()
        time.sleep(2)
    raise RuntimeError(f"Kodi did not reach Main: {driver.current_package}/{driver.current_activity}")


@pytest.fixture(scope="session")
def app_url():
    if os.environ.get("BSTACK_APP"):
        return os.environ["BSTACK_APP"]
    apk = fetch()
    cache = apk.with_suffix(".app_url")
    if cache.exists():
        return cache.read_text().strip()
    with open(apk, "rb") as f:
        r = requests.post(UPLOAD, auth=_auth(), files={"file": f}, timeout=900)
    r.raise_for_status()
    cache.write_text(r.json()["app_url"])
    return cache.read_text()


def pytest_generate_tests(metafunc):
    if "device" in metafunc.fixturenames:
        devices = DEVICES
        if os.environ.get("DEVICE"):
            devices = [(os.environ["DEVICE"], os.environ["OS_VERSION"])]
        metafunc.parametrize("device", devices, ids=[f"{d} ({v})" for d, v in devices])


@pytest.fixture
def kodi(app_url, device, request):
    user, key = _auth()
    opts = UiAutomator2Options()
    opts.app = app_url
    opts.auto_grant_permissions = True
    opts.set_capability(
        "bstack:options",
        {
            "userName": user,
            "accessKey": key,
            "deviceName": device[0],
            "osVersion": device[1],
            "projectName": "kodi",
            "buildName": os.environ.get("BUILD", "local"),
            "sessionName": request.node.name,
            "deviceLogs": True,
            "appiumVersion": os.environ.get("APPIUM_VERSION", "2.12.1"),
        },
    )
    driver = webdriver.Remote(HUB, options=opts)
    remote = AndroidRemote(driver)
    try:
        _first_run(driver)
    except Exception:
        driver.quit()
        raise
    yield remote
    out = pathlib.Path("artifacts")
    out.mkdir(exist_ok=True)
    name = re.sub(r"[^\w.-]+", "_", request.node.name).strip("_")
    driver.save_screenshot(str(out / f"{name}.png"))
    (out / f"{name}.log").write_text("\n".join(remote.poll_log()))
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
