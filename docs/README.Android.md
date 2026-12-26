![Kodi Logo](resources/banner_slim.png)

# Android build guide
This guide has been tested with Ubuntu 16.04 (Xenial) x86_64. It is meant to cross-compile Kodi for Android using **[Kodi's unified depends build system](../tools/depends/README.md)**. Please read it in full before you proceed to familiarize yourself with the build procedure.

It should work if you're using macOS. If that is the case, read **[macOS specific prerequisites](#34-macos-specific-prerequisites)** first.

## Table of Contents
1. **[Document conventions](#1-document-conventions)**
2. **[Install the required packages](#2-install-the-required-packages)**
3. **[Prerequisites](#3-prerequisites)**  
  3.1. **[Extract Android SDK](#31-extract-android-sdk)**  
  3.2. **[Configure Android SDK](#32-configure-android-sdk)**   
  3.3. **[Create a key to sign debug APKs](#33-create-a-key-to-sign-debug-apks)**
4. **[Get the source code](#4-get-the-source-code)**
5. **[Build tools and dependencies](#5-build-tools-and-dependencies)**  
  5.1. **[Advanced Configure Options](#51-advanced-configure-options)**  
6. **[Build binary add-ons](#6-build-binary-add-ons)**
7. **[Build Kodi](#7-build-kodi)**
8. **[Package](#8-package)**
9. **[Install](#9-install)**
10. **[Debugging Kodi](#10-debugging-kodi)**

## 1. Document conventions
This guide assumes you are using `terminal`, also known as `console`, `command-line` or simply `cli`. Commands need to be run at the terminal, one at a time and in the provided order.

This is a comment that provides context:
```
this is a command
this is another command
and yet another one
```

**Example:** Clone Kodi's current master branch:
```
git clone https://github.com/xbmc/xbmc kodi
```

Commands that contain strings enclosed in angle brackets denote something you need to change to suit your needs.
```
git clone -b <branch-name> https://github.com/xbmc/xbmc kodi
```

**Example:** Clone Kodi's current Krypton branch:
```
git clone -b Krypton https://github.com/xbmc/xbmc kodi
```

Several different strategies are used to draw your attention to certain pieces of information. In order of how critical the information is, these items are marked as a note, tip, or warning. For example:
 
> [!NOTE]  
> Linux is user friendly... It's just very particular about who its friends are.

> [!TIP]
> Algorithm is what developers call code they do not want to explain.

> [!WARNING]  
> Developers don't change light bulbs. It's a hardware problem.

**[back to top](#table-of-contents)** | **[back to section top](#1-document-conventions)**

## 2. Install the required packages
Install build dependencies needed to cross-compile Kodi for Android:
```
sudo apt install autoconf bison build-essential curl default-jdk flex gawk git gperf lib32stdc++6 lib32z1 lib32z1-dev libcurl4-openssl-dev unzip zip zlib1g-dev
```
> [!NOTE]  
> If you're running a 32bit Debian/Ubuntu distribution,  remove `lib32stdc++6 lib32z1 lib32z1-dev` from the command.

> [!NOTE]  
> Kodi's Android build compiles with the Java 21 toolchain, and Gradle needs JDK 17 or later to run. Check the java version by running `java --version`. If it is older than 21, install JDK 21 (`openjdk-21-jdk-headless` on Debian/Ubuntu) and set the `JAVA_HOME` environment variable to its home directory. Without a local JDK 21, Gradle downloads one.

**[back to top](#table-of-contents)**

## 3. Prerequisites
Building Kodi for Android requires Android NDK revision 28c (28.2.13676358). For the SDK just use the latest available.
Kodi CI/CD platforms currently use r28c for build testing and releases, so we recommend using r28c for the most tested build experience

* **[Android SDK](https://developer.android.com/studio/index.html)** (Look for `Get just the command line tools`)

### 3.1. Extract Android SDK
Create needed directories:
```
mkdir -p $HOME/android-tools/android-sdk-linux
```

Extract Android SDK Command line tools:
```
unzip $HOME/Downloads/commandlinetools-linux-15859902_latest.zip -d $HOME/android-tools/android-sdk-linux/
```

> [!NOTE]  
> Since we're using the latest SDK Command line tools available, filename can change over time. Adapt the `unzip` command accordingly.

### 3.2. Configure Android SDK
Before Android SDK can be used, you need to install the required packages:
```
cd $HOME/android-tools/android-sdk-linux/cmdline-tools/bin
```

```
./android sdk install platform-tools "platforms;android-37.0" "build-tools;37.0.0" "ndk;28.2.13676358" --sdk=../../
```

### 3.3. Create a key to sign debug APKs
All packages must be signed. The following command will generate a self-signed debug key. If the result is a cryptic error, it probably just means a debug key already existed.

```
keytool -genkey -keystore ~/.android/debug.keystore -v -alias androiddebugkey -dname "CN=Android Debug,O=Android,C=US" -keypass android -storepass android -keyalg RSA -keysize 2048 -validity 10000
```
  
**[back to top](#table-of-contents)** | **[back to section top](#3-prerequisites)**

## 4. Get the source code
Change to your `home` directory:
```
cd $HOME
```

Clone Kodi's current master branch:
```
git clone https://github.com/xbmc/xbmc kodi
```

## 5. Build tools and dependencies
Prepare to configure build:
```
cd $HOME/kodi/tools/depends
./bootstrap
```

> [!TIP]
> Look for comments starting with `Or ...` and only execute the command(s) you need.

Configure build for aarch64:
```
./configure --with-tarballs=$HOME/android-tools/xbmc-tarballs --host=aarch64-linux-android --with-sdk-path=$HOME/android-tools/android-sdk-linux --prefix=$HOME/android-tools/xbmc-depends
```

Or configure build for arm:
```
./configure --with-tarballs=$HOME/android-tools/xbmc-tarballs --host=arm-linux-androideabi --with-sdk-path=$HOME/android-tools/android-sdk-linux --prefix=$HOME/android-tools/xbmc-depends
```

Or configure build for x86:
```
./configure --with-tarballs=$HOME/android-tools/xbmc-tarballs --host=i686-linux-android --with-sdk-path=$HOME/android-tools/android-sdk-linux --prefix=$HOME/android-tools/xbmc-depends
```

Or configure build for x86_64:
```
./configure --with-tarballs=$HOME/android-tools/xbmc-tarballs --host=x86_64-linux-android --with-sdk-path=$HOME/android-tools/android-sdk-linux --prefix=$HOME/android-tools/xbmc-depends
```

> [!NOTE]  
> Android x86 and x86_64 are not maintained and are not 100% sure that everything works correctly!

Build tools and dependencies:
```
make -j$(getconf _NPROCESSORS_ONLN)
```

> [!TIP]
> By adding `-j<number>` to the make command, you can choose how many concurrent jobs will be used and expedite the build process. It is recommended to use `-j$(getconf _NPROCESSORS_ONLN)` to compile on all available processor cores. The build machine can also be configured to do this automatically by adding `export MAKEFLAGS="-j$(getconf _NPROCESSORS_ONLN)"` to your shell config (e.g. `~/.bashrc`).

> [!WARNING]  
> Look for the `Dependencies built successfully.` success message. If in doubt run a single threaded `make` command until the message appears. If the single make fails, clean the specific library by issuing `make -C target/<name_of_failed_lib> distclean` and run `make`again.

### 5.1. Advanced Configure Options


**All platforms:**

```
--with-toolchain=<path>
```
  specify path to toolchain. Auto set for android. Defaults to xcode root for darwin, /usr for linux

```
--enable-debug=<yes:no>
```
  enable debugging information (default is yes)

```
--disable-ccache
```
  disable ccache

```
--with-tarballs=<path>
```
  path where tarballs will be saved [prefix/xbmc-tarballs]

```
--with-cpu=<cpu>
```
  optional. specify target cpu. guessed if not specified

```
--with-linker=<linker>
```
  specify linker to use. (default is ld)

```
--with-platform=<platform>
```
  target platform

```
--with-target-cflags=<cflags>
```
  C compiler flags (target)

```
--with-target-cxxflags=<cxxflags>
```
  C++ compiler flags (target)

```
--with-target-ldflags=<ldflags>
```
  linker flags. Use e.g. for -l<lib> (target)

```
--with-ffmpeg-options
```
  FFmpeg configure options, e.g. --enable-vaapi (target)


**Android Specific:**

```
--with-ndk-api=<ndk number>
```
  specify ndk level (optional for android), default is 24.

```
--with-ndk-path=<path>
```
  specify path to ndk (optional for android), default is sdk_path/ndk/28.2.13676358

```
--with-sdk-path=<path>
```
  specify path to sdk (required for android only)


**[back to top](#table-of-contents)** | **[back to section top](#5-build-tools-and-dependencies)**

## 6. Build binary add-ons
You can find a complete list of available binary add-ons **[here](https://github.com/xbmc/repo-binary-addons)**.

Change to Kodi's source code directory:
```
cd $HOME/kodi
```

Build all add-ons:
```
make -j$(getconf _NPROCESSORS_ONLN) -C tools/depends/target/binary-addons
```

Build specific add-ons:
```
make -j$(getconf _NPROCESSORS_ONLN) -C tools/depends/target/binary-addons ADDONS="audioencoder.flac pvr.vdr.vnsi audiodecoder.snesapu"
```

Build a specific group of add-ons:
```
make -j$(getconf _NPROCESSORS_ONLN) -C tools/depends/target/binary-addons ADDONS="pvr.*"
```

Clean-up binary add-ons:
```
make -C tools/depends/target/binary-addons clean
```

For additional information on regular expression usage for ADDONS_TO_BUILD, view ADDONS_TO_BUILD section located at [Kodi add-ons CMake based buildsystem](../cmake/addons/README.md)

**[back to top](#table-of-contents)**

## 7. Build Kodi
Configure and build Kodi using the default build directory, `$HOME/kodi/build`.

```sh
cd "$HOME/kodi"
make -C tools/depends/target/cmakebuildsys
cd "$HOME/kodi/build"
make -j$(getconf _NPROCESSORS_ONLN)
```

> [!TIP]
> To build elsewhere, pass `BUILD_DIR="$HOME/kodi-build"` to the `cmakebuildsys` command and change into that directory before running `make`.

**[back to top](#table-of-contents)**

## 8. Package
CMake generates a target called `apk` which will package Kodi ready for distribution.

Create package:
```
make apk
```

The packaging step copies the APK to the source directory, `$HOME/kodi`. The filename includes the ABI and build type, e.g. `kodiapp-arm64-v8a-debug.apk`.

**[back to top](#table-of-contents)**

## 9. Install
Use a test device or emulator with an ABI supported by your APK. For a physical device, enable **USB debugging**, connect it via USB and authorize your computer on the device.

Use the platform tools installed in [section 3.2](#32-configure-android-sdk) to list the available devices.

```sh
export PATH="$HOME/android-tools/android-sdk-linux/platform-tools:$PATH"
adb devices -l
```

Set `serial` to the first field of the line for your test device. Replace the example APK name with the one you built. The device should report `1` when booted and list the APK's ABI.

```sh
serial="<device-id>"
apk="$HOME/kodi/kodiapp-arm64-v8a-debug.apk"
adb -s "$serial" shell getprop sys.boot_completed
adb -s "$serial" shell getprop ro.product.cpu.abilist
```

For a fresh install, run the following command.

```sh
adb -s "$serial" install "$apk"
```

> [!WARNING]
> A debug build may use a different signing key from an existing Kodi installation. Uninstalling Kodi can erase its profile. Use a separate test device or emulator to protect your data.

**[back to top](#table-of-contents)**

## 10. Debugging Kodi
Use the same shell and the `serial` and `apk` values from [section 9](#9-install). To update a compatible test build signed with the same key, run the following command.

```sh
adb -s "$serial" install -r "$apk"
```

Launch Kodi on the selected device or emulator.

```sh
adb -s "$serial" shell am start -n org.xbmc.kodi/org.xbmc.kodi.Splash
```

Read the device log or filter by tag. Press Ctrl+C to stop each command.

```sh
adb -s "$serial" logcat
adb -s "$serial" logcat -s Kodi:V
```

If Kodi is unresponsive, force-stop the app.

```sh
adb -s "$serial" shell am force-stop org.xbmc.kodi
```

To enable CheckJNI for newly launched apps, run this before starting Kodi.

```sh
adb -s "$serial" shell setprop debug.checkjni 1
```

For native debugging, see [Debug pre-built APKs in Android Studio](https://developer.android.com/studio/debug/apk-debugger). Keep the matching unstripped native libraries from your build.

**[back to top](#table-of-contents)** | **[back to section top](#10-debugging-kodi)**

