# Copyright (C) 2026 Team Kodi
# This file is part of Kodi - https://kodi.tv
#
# SPDX-License-Identifier: GPL-2.0-or-later
# See LICENSES/README.md for more information.

import os
import time

import pytest

SAMPLE_URL = os.environ.get(
    "SAMPLE_URL",
    "https://test-videos.co.uk/vids/bigbuckbunny/mp4/h264/360/Big_Buck_Bunny_360_10s_1MB.mp4",
)
SETTLE = 10


def test_launch_survives_navigation(kodi):
    time.sleep(SETTLE)
    for key in kodi.smoke_keys:
        kodi.press(key)
        time.sleep(1)
    assert kodi.running()
    assert not kodi.crashed()


@pytest.mark.platforms("android")
def test_play_sample(kodi):
    time.sleep(SETTLE)
    kodi.open_url(SAMPLE_URL, "video/mp4")
    assert kodi.wait_for_log("VideoPlayer::OpenFile:")
    time.sleep(10)
    assert kodi.running()
    assert not kodi.crashed()
