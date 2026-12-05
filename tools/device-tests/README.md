# Device smoke tests

Appium tests that install a Kodi nightly on real devices in the BrowserStack
App Automate cloud and check that it starts and plays a video.

Kodi draws its own GUI, so there are no accessibility elements to select.
The tests send remote-style key presses and assert on the device log.

## Running

```sh
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
export BROWSERSTACK_USERNAME=... BROWSERSTACK_ACCESS_KEY=...
.venv/bin/python -m pytest -n 5
```

The newest Android arm64 nightly is downloaded from mirrors.kodi.tv and
uploaded once per build. Set `BSTACK_APP` to test an already uploaded app,
or `DEVICE` and `OS_VERSION` to run on a single device. The device log and a
screenshot of each test are written to `artifacts/`.

## Adding a platform

`AndroidRemote` in `conftest.py` is the only platform-specific part: it maps
`up`/`down`/`select`/`back` to key codes and reads the device log. Another
platform needs its own adapter and first-run handling; the tests stay the
same.
