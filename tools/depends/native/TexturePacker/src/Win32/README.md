# TexturePacker for Windows

Kodi's Windows build does not compile TexturePacker. It uses a prebuilt
`TexturePacker.exe`, which `download-dependencies.bat` installs from the
`TexturePacker-*.7z` package listed in
`project/BuildDependencies/scripts/0_package.native-win32.list`.

Follow these steps to rebuild that executable and make a new package.

## Requirements

* Visual Studio 2022 with the "Desktop development with C++" workload
* CMake 3.30.6 or newer (the one bundled with Visual Studio is fine)
* 7-Zip

## 1. Get the x64 dependencies

TexturePacker uses `giflib`, `libpng`, `libjpeg-turbo`, `zlib` and `lzo2`
from `project\BuildDependencies\x64`:

1. Run `tools\buildsteps\windows\x64\download-dependencies.bat`.
2. Build Kodi for x64 in the **Release** configuration. This builds `lzo2`
   and installs `lzo2.lib` into `project\BuildDependencies\x64`.
   `download-dependencies.bat` empties that folder, so build Kodi again after
   running it.

## 2. Build TexturePacker

In a PowerShell window, from an empty work directory:

```powershell
# Use forward slashes, e.g. "C:/src/kodi": CMake treats backslashes as escapes
$KODI = "<kodi>"

cmake -S $KODI/tools/depends/native/TexturePacker/src -B tp-build `
      -G "Visual Studio 17 2022" -A x64 `
      -DKODI_SOURCE_DIR="$KODI" `
      -DCMAKE_PREFIX_PATH="$KODI/project/BuildDependencies/x64" `
      -DZLIB_LIBRARY="$KODI/project/BuildDependencies/x64/lib/libzs.lib"
cmake --build tp-build --config Release
```

`ZLIB_LIBRARY` must point to the static zlib library. Otherwise CMake picks
the import library and `TexturePacker.exe` depends on `libz.dll`.

The result is `tp-build\Release\TexturePacker.exe`.

## 3. Make the package

The package is named `TexturePacker-x64-v143-<yyyymmdd>.7z`. It contains a
folder with the same name as the package, holding
`tools\TexturePacker\TexturePacker.exe`:

```powershell
$PKG = "TexturePacker-x64-v143-$(Get-Date -Format yyyyMMdd)"
New-Item -ItemType Directory -Force "$PKG\tools\TexturePacker" | Out-Null
Copy-Item tp-build\Release\TexturePacker.exe "$PKG\tools\TexturePacker\"
7z a "$PKG.7z" $PKG
```

Upload the package to the Kodi mirror (`build-deps/win32`) and update its
name in `project/BuildDependencies/scripts/0_package.native-win32.list`.
