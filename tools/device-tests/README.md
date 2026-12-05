# Device smoke tests

Appium tests that install a Kodi nightly on real Android and iOS devices in
the BrowserStack App Automate cloud and check that it starts and, on Android,
plays a video.

Kodi draws its own GUI, so there are no accessibility elements to select.
The tests send remote-style key presses (swipes on iOS) and assert on the
device log.

## Running

```sh
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
export BROWSERSTACK_USERNAME=... BROWSERSTACK_ACCESS_KEY=...
.venv/bin/python -m pytest -n 5
```

The newest Android arm64 and iOS nightlies are downloaded from
mirrors.kodi.tv and uploaded once per build. Set `BSTACK_APP_ANDROID` or
`BSTACK_APP_IOS` to test an already uploaded app, or `PLATFORM`, `DEVICE` and
`OS_VERSION` to run on a single device. The device log and a screenshot of
each test are written to `artifacts/`.

On iOS only the launch test runs: Kodi's info-level log lines do not reach
the device syslog and the app cannot be handed a URL to play.

## Adding a platform

Each platform has an adapter class in `conftest.py` (`AndroidRemote`,
`IosRemote`) that sends input, reads the device log and handles first run.
Another platform needs its own adapter, a nightly location in
`fetch_nightly.py` and entries in `DEVICES`; the tests stay the same.
