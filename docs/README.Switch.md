# Nintendo Switch

Kodi runs on the Nintendo Switch as a homebrew NRO under Atmosphère. This is a
GLES platform: video is decoded in software or through NVDEC and presented with
a GLES renderer, and Horizon's applet services are used for input, audio,
network and storage.

## Requirements

- [devkitPro](https://devkitpro.org/) with the `devkitA64` toolchain and
  `libnx`. The toolchain file is `cmake/toolchain-switch.cmake`.
- Switch builds of Kodi's dependencies. The platform expects them in a prefix
  selected by `SWITCH_PREFIX` (default: `$HOME/kodi-switch`):
  - `portlibs/` - curl, OpenSSL, sqlite3, ffmpeg (shared libraries disabled),
    libxml2, lzma, fmt, spdlog and the other libraries Kodi links;
  - `python-prefix/` - CPython 3.14 built for Switch as a static library with
    its standard library available as a directory tree;
  - `build-isa/` (optional) - `inputstream.adaptive` and its Bento4/mpegts
    dependencies, built for Switch;
  - `build-iptv/` (optional) - `pvr.iptvsimple`, built for Switch with prefixed
    entry points (`PVR_ADDON_Create`).
- The libnx cURL/OpenSSL ports must be built without a CA bundle path; Kodi
  preloads its bundled CA blob at startup.

## Build

`SWITCH_PREFIX` is used by the platform code, but the toolchain only searches
its `portlibs/` directory when `KODI_SWITCH_PORTLIBS` is set. Export both, and
point CMake at a host-built TexturePacker (the target one cannot run on the
build machine):

```sh
source /etc/profile.d/devkit-env.sh
export KODI_SWITCH_PORTLIBS="$HOME/kodi-switch/portlibs"
# Build once for the host, from tools/depends/native/TexturePacker.
export WITH_TEXTUREPACKER="$HOME/kodi-switch/host/bin/kodi-TexturePacker"
cmake -S . -B build-switch \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-switch.cmake \
  -DCORE_SYSTEM_NAME=switch \
  -DCMAKE_BUILD_TYPE=Release \
  -DWITH_TEXTUREPACKER="$WITH_TEXTUREPACKER"
cmake --build build-switch
```

The result is `build-switch/kodi.bin`. It is packaged into an NRO with the NRO
tool of choice (`elf2nro` or `nxlink`-compatible packagers); the NRO is started
by hbmenu or a forwarder.

## Runtime layout

The NRO expects a Kodi data tree on the SD card:

```
switch/kodi/
  addons/        Kodi's system add-ons, skins and language data
  media/         splash and GUI sounds
  system/        keymaps and settings definitions
  python/        CPython standard library
  .kodi/         profile (created on first run)
```

The platform sets `HOME`, `KODI_HOME` and `KODI_BIN_HOME` to
`sdmc:/switch/kodi` before the settings component is created, and creates the
directory and its `temp` subdirectory when missing. A distribution with a
different root must change those constants in `PlatformSwitch.cpp`.

Horizon has no time zone database. The platform asks the console's time service
for the current UTC offset and builds a fixed POSIX `TZ` string from it, falling
back to UTC. Create `sdmc:/switch/kodi/timezone.txt` containing a POSIX TZ
string such as `EST5EDT` or `CET-1CEST,M3.5.0,M10.5.0/3` to override it
(including DST rules). The value is read once at startup.

## Optional binary add-ons

Horizon has no dynamic linker, so binary add-ons cannot be loaded from a
`.so`/`.a` at runtime. If the archives are present in `SWITCH_PREFIX` at
configure time, CMake links them into `kodi.bin` and the platform's
`switch_dlopen` shim resolves the three entry points `CAddonDll` needs:

- `inputstream.adaptive` (`SWITCH_LINK_INPUTSTREAM_ADAPTIVE`, default ON);
- `pvr.iptvsimple` (`SWITCH_LINK_PVR_IPTVSIMPLE`, default ON).

Without those archives the build is complete and binary add-ons simply report
"no dynamic linker on Horizon OS". The add-on folders (`addon.xml` and
resources) still have to be installed in the runtime as usual, and a linked
add-on's `addon.xml` must list `switch` (or `all`) in `platform` and name a file
with the `library_switch` attribute. That file must exist in the add-on folder,
although its contents are never read: `switch_dlopen` matches the add-on id in
the path. Without the file `CAddonDll::GetDllPath` fails before the shim runs.

## Diagnostics

Before Kodi's logging exists, `switch_trace()` appends one line to
`sdmc:/switch/kodi/boot.log` and to stdout. It is used by `switch_preinit`, the
static constructor and the terminate handler; once logging is up, everything
uses `CLog`. The file is opened and closed per line because Horizon's FAT
driver returns `EIO` for a second handle while a file is open for writing, and
that is exactly when the log is most useful.

## Known limitations

- Binary add-ons require the static-link build described above.
- The platform has no hardware video reference clock; playback uses the audio
  clock.
- The docked/handheld switch is detected once per second and recreates the EGL
  surface at the new resolution.
