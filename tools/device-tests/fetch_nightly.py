# Copyright (C) 2026 Team Kodi
# This file is part of Kodi - https://kodi.tv
#
# SPDX-License-Identifier: GPL-2.0-or-later
# See LICENSES/README.md for more information.

"""Download the newest Kodi Android nightly and print its local path."""
import pathlib
import re
import sys

import requests

BASE = "https://mirrors.kodi.tv/nightlies/android/{abi}/master/"


def fetch(abi="arm64-v8a", dest="."):
    base = BASE.format(abi=abi)
    names = re.findall(r'href="(kodi-\d{8}-[0-9a-f]+-master-[^"]+\.apk)"', requests.get(base, timeout=60).text)
    if not names:
        raise SystemExit(f"no nightly found at {base}")
    name = sorted(names)[-1]
    path = pathlib.Path(dest) / name
    if not path.exists():
        with requests.get(base + name, stream=True, timeout=600) as r:
            r.raise_for_status()
            with open(path, "wb") as f:
                for chunk in r.iter_content(1 << 20):
                    f.write(chunk)
    return path


if __name__ == "__main__":
    print(fetch(*sys.argv[1:]))
