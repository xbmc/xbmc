# Copyright (C) 2026 Team Kodi
# This file is part of Kodi - https://kodi.tv
#
# SPDX-License-Identifier: GPL-2.0-or-later
# See LICENSES/README.md for more information.

import os
import time

from conftest import PKG

SAMPLE_URL = os.environ.get(
    "SAMPLE_URL",
    "https://test-videos.co.uk/vids/bigbuckbunny/mp4/h264/360/Big_Buck_Bunny_360_10s_1MB.mp4",
)
SETTLE = 10


def test_launch_survives_navigation(kodi):
    time.sleep(SETTLE)
    for key in ("down", "down", "right", "back", "up"):
        kodi.press(key)
        time.sleep(1)
    assert kodi.foreground() == PKG
    assert not kodi.crashed()


def test_play_sample(kodi):
    time.sleep(SETTLE)
    kodi.driver.execute_script(
        "mobile: startActivity",
        {
            "package": PKG,
            "action": "android.intent.action.VIEW",
            "uri": SAMPLE_URL,
            "mimeType": "video/mp4",
        },
    )
    assert kodi.wait_for_log("VideoPlayer::OpenFile:")
    time.sleep(10)
    assert kodi.foreground() == PKG
    assert not kodi.crashed()
