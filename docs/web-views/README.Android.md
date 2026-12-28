![Kodi Logo](../resources/banner_slim.png)

# Web views on Android
This document describes how Kodi shows web pages on Android through the Android System WebView. It covers how the backend works, how to build and run it, what has been verified and on what, and what is still open. It is written for Kodi developers working on Android and for anyone who takes this code further. The web view layer that all platforms share is described in the **[web view design](../design/web-views/README.md)**, and HbbTV in the **[HbbTV design](../design/hbbtv/README.md)**. The contract every engine meets is described in the **[engine contract](README.Engine.md)**.

## Table of Contents
1. **[What it is](#1-what-it-is)**  
  1.1. **[Engine and process model](#11-engine-and-process-model)**  
  1.2. **[How a page reaches the screen](#12-how-a-page-reaches-the-screen)**  
  1.3. **[Input](#13-input)**  
  1.4. **[Audio, video and DRM](#14-audio-video-and-drm)**  
  1.5. **[Source files](#15-source-files)**  
2. **[Build](#2-build)**
3. **[Runtime requirements](#3-runtime-requirements)**
4. **[Using it](#4-using-it)**
5. **[What was verified](#5-what-was-verified)**
6. **[Known limitations and open problems](#6-known-limitations-and-open-problems)**
7. **[Next steps](#7-next-steps)**

## 1. What it is
Kodi shows web pages for two features:
- *Web apps* are add-ons of type `kodi.webapp` (`addons/kodi.webapp/webapp.xsd`), which Kodi's web player shows full screen in place of a video.
- *HbbTV applications* are the interactive applications broadcasters signal with their channels, shown above the channel's video.

Both open *web views* through `CWebViewManager` (`xbmc/web`), which hands them to the platform's backend behind `IWebBackend`. On Android that backend is `jni::CJNIXBMCWebView`, whose views are instances of the Java class `XBMCWebView`, an `android.webkit.WebView`.

**[back to top](#table-of-contents)**

### 1.1. Engine and process model
- **Engine.** The backend uses the WebView implementation the device has selected, through `android.webkit` and `androidx.webkit`. Kodi ships no engine. The WebView runs in Kodi's process and starts a sandboxed renderer process for its pages.
- **Engine add-on.** The backend's engine add-on is `webengine.kodi.builtin.androidwebview`, a system add-on that names no program and is the default of the setting `web.engine`. With the add-on disabled, Kodi starts no web view backend.
- **One thread for all views.** Every view lives on Android's UI thread, as Chromium calls its display code from the UI thread whichever thread it runs on. Kodi's calls into the backend are posted to the UI thread and return without waiting for it; the one exception is `PrepareEngine()` with a cancel event, see [section 6](#6-known-limitations-and-open-problems).
- **Calls back into Kodi.** The views call Kodi (`IWebBackendObserver`) on the UI thread, and for documents and resources on the WebView's own threads. While a call on the UI thread runs, it may wait for Kodi's threads, so Kodi's display mode switch (`CXBMCApp::SetDisplayMode()`) does not wait for the UI thread meanwhile (`CXBMCApp::CUiThreadWaits`).
- **Frame callback.** Kodi takes Android's frame callback on a thread of its own, `FrameCallback`, at `THREAD_PRIORITY_VIDEO`. Kodi's rendering and its video clock follow that callback, so work of the views on the UI thread does not hold them up.
- **Start and stop.**
  - The engine starts with the first view. With HbbTV enabled it also starts ahead of any view: when the PVR manager starts, and when a channel signals applications. That warm-up builds one WebView on the UI thread, which the first view takes, so that its opening does not stall the video.
  - Kodi's stop closes the views without waiting for the UI thread. When the activity is destroyed, the views are destroyed on the UI thread before the activity waits for Kodi's threads to end.
- **Storage.**
  - Where the WebView supports profiles (`MULTI_PROFILE` and `DELETE_BROWSING_DATA`), each storage profile of a view is a WebView profile, named by a key that differs between Kodi profiles. The WebView keeps its profiles outside the Kodi profile.
  - Without profiles, all views share the WebView's one store.
  - The cookies of a view are flushed to disk when it closes.
- **Page setup.**
  - JavaScript and DOM storage are on. Pages start their media without a user gesture.
  - A page without a viewport of its own lays out at the display's size in pixels.
  - The views expose no accessibility tree: with an accessibility service enabled, building it on a page's first focus stalled Kodi's video.
  - `window.close()` reaches Kodi as `OnViewExit()` (`onCloseWindow`), where Chromium closes the window.
- **Requests.**
  - A page's requests to Kodi arrive as `window.prompt()` calls carrying the owner's marker (`onJsPrompt`). The UI thread waits for Kodi's answer.
  - Main-frame documents an owner takes over, the resources of owned schemes and content filtering go through `shouldInterceptRequest`. A supplied document gets the cookies of the profile's cookie manager, and the cookies it sets go back into it.
  - In a view with content filters, Kodi's shared rule matcher (`CContentFilterViews`) decides each load the WebView offers to `shouldInterceptRequest`, and a blocked load is answered with status 403. Element hiding rules are applied to each document by a document-start script that asks Kodi for the document's style.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.2. How a page reaches the screen
Kodi renders into an EGL surface on the `SurfaceView` of its activity, with or without web views. To show a view, the web view manager asks `CWinSystemAndroid` for a *page layer*.

- **Capabilities.** A window system states what its page layers take in a `PageLayerCaps` (`xbmc/windowing/PageLayer.h`). `CPageLayersAndroid::GetCaps()` returns the same value every time: native views of kind `ANDROID_VIEW`, and an OpenGL top layer. It takes no buffers, uses no display planes and offers no place for a page's video on Kodi's video layer. `GetCaps()` reads no state, so neither the OpenGL ES version, nor a top-layer surface, nor the features of the WebView change them: they hold from the creation of the window system on, before Kodi's window exists. The capabilities of every window system hold at least from the creation of its window. The web view manager decides from them:
  - views can be shown wherever the capabilities take what the backend hands over, its `ANDROID_VIEW`, so on every Android device;
  - the backend's `VIDEO_LAYER` capability is never offered.
- **When the page window is made.** One view is shown at a time, in a page layer of its own.
  - When a view is to be shown, `CWebViewManager::SetViewVisible()` has the window system create a page layer and shows it, outside the manager's lock. `CPageLayersAndroid::Create()` makes only the Java object, `XBMCPageLayer`. The window needs Kodi's activity and its window token and lives on the UI thread, which Kodi's threads do not wait for.
  - Showing the layer posts to the UI thread. There the layer makes its window, unless the view handed to it made it first, and adds it to the window manager.
  - When the view hides or closes, the layer's window is removed and the layer released.
  - No window is made while Kodi's activity is missing or shutting down, and the attached windows are removed when the activity is destroyed, before it waits for Kodi's threads.
- **Where the page window is.** The window is a panel window (`TYPE_APPLICATION_PANEL`) attached to Kodi's activity window, above Kodi's surfaces. It covers the whole display, as Kodi's GUI above the page does. It lives on the UI thread, with the views. It holds:
  - the page's `WebView`, in a slot that shows once Kodi has placed the page;
  - above it the *top layer*: a `SurfaceView` on top (`setZOrderOnTop`), with a transparent surface into which Kodi draws the part of its GUI that shows above the page.
- **Order.** From bottom to top:
  - Kodi's own surfaces, with the video and the GUI below the page;
  - the page;
  - the top layer, with the GUI above the page: dialogs, the OSD, the web OSD, notifications.

  An HbbTV application's page is transparent and lies above the broadcast video. A web app's page takes the place of the video.
- **Placement.**
  - The manager asks the shown view's owner each frame where its page is, and hands the place to the layer in fractions of Kodi's screen.
  - The layer lays the WebView out at the aspect ratio of the size its page is written for, and at a size covering both the display and the page's place. It then scales the view down onto that place. Kodi's view settings therefore act on a page as on a video. The layout box only grows, as the view draws only within the size of its last layout.
  - A web app that names a viewport (`<viewport width="..." height="..."/>`) is zoomed so that the viewport fills the width of the box. Where the WebView runs scripts at document start, a script holds the page's viewport element at the viewport's width. HbbTV applications are fitted the same way, to the 1280x720 application plane unless their web app names a viewport.
  - The layer places the page again when Kodi's window changes its size on the display.
- **Rendering the GUI above a page.** While the top layer has a surface, and the OpenGL ES context Kodi gets reports version 3 or later, that part of Kodi's GUI renders into a framebuffer (`CTopLayerGL`). On each frame in which the GUI drew, it is copied to an EGL window surface on the top layer's surface, just before Kodi swaps its own frame.
- **No page, no window.** Without a shown view there is no page layer, no panel window and no top-layer surface, and Kodi's GUI renders as without web views. The frame path then only adds a check, under a lock, for a top-layer surface.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.3. Input
While a page shows, the page layer's window has the focus, and Android delivers key events to it.

- **Keys.**
  - The window hands each key to the page's input first. The backend asks the web view manager's key router whether the key belongs to the page or to Kodi, or is to be held until its release or until Kodi's hold time has passed.
  - A key for the page is dispatched to the WebView. The select key of a remote goes in as Enter, with the scan code of an Enter key. Back goes in as Escape, as the WebView keeps Back for the system.
  - A key for Kodi goes on to Kodi's own key handling (`CAndroidKey`), media keys included. A held key that turns out to be Kodi's goes there on its release.
- **Media keys.** Chromium hands a media key the page does not consume back to the system, which would send it to Kodi's media session as well. Where the WebView runs scripts at document start, a script marks those keys handled, and the page still gets them.
- **Remotes.** Some keys reach Kodi as actions: those from the event server and JSON-RPC `Input.*`. The ones the key router gives to the page go to it through `IWebBackend::SendKey()`, as Android key events. The keys covered are the arrows, OK as Enter, Back as Escape, page up and page down, the digits, the color keys (`AKEYCODE_PROG_RED` to `AKEYCODE_PROG_BLUE`), and play, pause, play/pause, stop, fast forward and rewind.
- **Touch and pointer.**
  - The page's owner, the web player or the HbbTV bridge, decides whether the page takes pointer input.
  - While it does not, the page layer's window takes no touch, and touches reach Kodi's window below.
  - While it does, the window takes every touch and pointer event on the display, and hands them to the WebView. Android gives a whole gesture to the window it starts in, so the window follows the page's choice before a gesture starts.
- **Text.**
  - In a web app, OK on a focused text field opens Kodi's keyboard, unless a keyboard with letter keys is attached: a non-virtual input device with the keys A to Z. With one, the keys go to the field directly. The keyboard's confirm button is labelled by the field's enter action and does it: Go, Search and Send send Enter, Next and Previous move the focus to the next or previous text field, OK and Done send nothing.
  - A tap on a field raises the WebView's own keyboard, not Kodi's.
  - Kodi's keyboard puts its text into the field by script, in the main frame and in frames of the main frame's origin.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.4. Audio, video and DRM
- **Media.** The WebView decodes a page's audio and video itself and draws the video into the page. It plays the audio through the system mixer, beside Kodi's audio output and out of reach of Kodi's volume and mute. The backend offers pages neither Kodi's video layer nor Kodi's audio engine, and no choice of software decoding.
- **Under HbbTV.** The video below an HbbTV application is Kodi's own playback of the channel.
- **Audio focus.** While a view is open, Kodi ignores a loss of the audio focus: media in a view take the focus, and the view is part of Kodi's own playback.
- **Media state.** A document-start script reports the state of the media of every frame to Kodi: video, audio, playing or paused. The web player takes that state as its own playback state, and Kodi keeps the screen on while a page's media play.
- **Media session.** For a web app, Android's media session reports playing, paused or stopped as the page's media play, pause or hold none. Its Play and Pause buttons send the page the play/pause key, Play only while the page does not play and Pause only while it plays.
- **Key systems.** The WebView offers pages the platform's Widevine through `MediaDrm`, and ClearKey.
  - The backend states that the platform has key systems (`PLATFORM_KEY_SYSTEMS`) where `MediaDrm` supports Widevine, but names none: a script the web view manager adds to the main frame asks the engine, and reports what it grants.
  - The WebView asks the app for protected media access (`RESOURCE_PROTECTED_MEDIA_ID`). The backend grants it to views that may use encrypted media, and denies every other permission request.
- **CDMs.** Kodi hands the WebView no CDM.
- **Owned schemes.** Chromium counts a page of a custom scheme the app handles itself as insecure and keeps encrypted media from it. The resources of Kodi's own schemes (`orb`, for HbbTV applications) are therefore served at `//appassets.androidplatform.net/<scheme>/...`, which the backend answers itself, in the scheme of the page that loads them.
- **HbbTV and DRM.** HbbTV applications get key systems only while "Allow DRM-protected video" is on.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.5. Source files

| Part | Files |
|---|---|
| Backend, `CreateWebBackend()` | `xbmc/platform/android/activity/JNIXBMCWebView.h`, `JNIXBMCWebView.cpp` |
| Views | `tools/android/packaging/xbmc/src/XBMCWebView.java.in` |
| Page layers | `xbmc/windowing/android/PageLayerAndroid.h`, `PageLayerAndroid.cpp`, `xbmc/platform/android/activity/JNIXBMCPageLayer.h`, `JNIXBMCPageLayer.cpp`, `tools/android/packaging/xbmc/src/XBMCPageLayer.java.in` |
| Top layer | `xbmc/rendering/TopLayerGL.h`, `TopLayerGL.cpp` |
| Window system hooks | `xbmc/windowing/android/WinSystemAndroid.h`, `WinSystemAndroid.cpp`, `WinSystemAndroidGLESContext.h`, `WinSystemAndroidGLESContext.cpp` |
| Frame callback thread, shutdown | `tools/android/packaging/xbmc/src/Main.java.in` |
| Media session | `xbmc/platform/android/activity/XBMCApp.cpp`, `JNIXBMCMediaSession.cpp` |
| HbbTV polyfill | `cmake/scripts/common/HbbTVPolyfill.cmake`, `tools/depends/target/orb-polyfill` |

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

## 2. Build
Kodi for Android is built as **[docs/README.Android.md](../README.Android.md)** describes, with these requirements; the web view backend adds none:
- Android NDK 28.2.13676358 (r28c); `--with-ndk-path` defaults to it within the SDK, and `--with-ndk-api` to 24;
- the SDK platform `android-37.0` and build tools 37.0.0;
- the Java 21 toolchain, with JDK 17 or later to run Gradle;
- Gradle 9.4.1 through the wrapper, with Android Gradle plugin 9.2.0;
- `compileSdk` and `targetSdk` 37, `minSdk` 24 (`cmake/platform/android/android.cmake`).

The web view backend has no CMake switch on Android: every Android build has it.
- `HAS_WEB_BACKEND` is defined (`cmake/scripts/android/ArchSetup.cmake`), and the backend, the page layers, the top layer, the web player and the web OSD are compiled.
- `XBMCWebView.java` and `XBMCPageLayer.java` are generated into the package with the other Java sources.
- Gradle adds `androidx.webkit:webkit:1.18.0` to the app's dependencies.
- The manifest sets `android:usesCleartextTraffic="true"`; with it, the WebView loads pages and their resources over http.
- The HbbTV polyfill is downloaded and assembled by CMake into `system/hbbtv`, and packaged with Kodi's other system files. It is ORB at the commit pinned in `tools/depends/target/orb-polyfill/ORB-POLYFILL-VERSION`, with Kodi's patches. Its archive is fetched from GitHub into the tarball directory when the build runs, unless a copy with the pinned SHA-512 is there already.

**[back to top](#table-of-contents)**

## 3. Runtime requirements
- **A WebView.** Kodi uses the WebView implementation the device has selected. Kodi creates its backend on every Android device and does not check for a WebView at start, so "Web apps" shows on Home. If the WebView cannot start, each view is reported unavailable with the WebView's error; with HbbTV enabled the warm-up also logs `starting WebView runtime failed`.
- **OpenGL ES 3** for Kodi's GUI above a page: the OpenGL ES context Kodi gets has to report version 3 or later. Otherwise the top layer does not start, and that part of the GUI renders into Kodi's own surface, below the page.
- **WebView features**, checked at run time through `androidx.webkit`:

| Feature | Used for | Without it |
|---|---|---|
| `DOCUMENT_START_SCRIPT` | Kodi's scripts in every document: the viewport, the media keys, the web view manager's scripts | the viewport and the web view manager's scripts go only into documents the owner supplies, which web apps do not have: a web app's page lays out by its own viewport element, or without one at the WebView's default width, and reports no key systems; the media keys are not marked handled |
| `WEB_MESSAGE_LISTENER` with `DOCUMENT_START_SCRIPT` | element hiding, media state reports | no element is hidden, logged as `the WebView hides no elements of the content rules`; no media state is reported, logged as `the WebView reports no media state of the page` |
| `MULTI_PROFILE` with `DELETE_BROWSING_DATA` | storage profiles | all views share one store, logged at warm-up, where there is one, as `WebView without profiles: the views of all storage profiles share one store`; a storage clear is answered at once and clears nothing |

- **Widevine in `MediaDrm`** for encrypted media. Without it, `System.SupportsWebKeySystems` is false and "Allow DRM-protected video" is hidden.

**[back to top](#table-of-contents)**

## 4. Using it
**Web apps.** Kodi ships no web app. Estuary's Home has a "Web apps" item that lists the web apps; Estuary's skin settings can hide it. A web app plays as a page in the web player, full screen. The web OSD offers navigation above the page.

**HbbTV.** HbbTV needs a PVR add-on that delivers a channel's Application Information Table. It can do so as a stream of type `PVR_CODEC_TYPE_AIT`, or as the URL of an XML AIT in the stream property `PVR_STREAM_PROPERTY_AITURL` (`aiturl`). The settings are in **Settings > PVR & Live TV > Playback > HbbTV**:

| Setting | Default | On Android |
|---|---|---|
| Enable HbbTV applications | off | shown |
| Start HbbTV applications automatically | off | shown |
| Content filter lists | `easyprivacy` | shown |
| Allow DRM-protected video | on | shown where `MediaDrm` supports Widevine |
| Allow software decoding | off | hidden, the backend offers no choice |
| Clear HbbTV application data | action | shown from the Advanced settings level |

The **[HbbTV design](../design/hbbtv/README.md)** describes how an application starts (the red key, the OSD button, `PVR.HbbTVLaunch()`) and how keys are shared between the application and Kodi.

**HbbTV web apps.** A web app whose manifest has an `<hbbtv/>` element runs its page as an HbbTV application. It uses the same bridge and polyfill, without a channel.

**Media session.** While a web app plays, the system's media controls show it, and their Play and Pause buttons act on the page's media.

**[back to top](#table-of-contents)**

## 5. What was verified
The Android code as it is here was built for arm64-v8a and x86_64, and the x86_64 build ran on the emulator ("This tree" below); the build differs from this tree only in files for Linux and in these notes. The other runs were made with builds that differ from it. The setups:

| Item | Android Emulator | Phone |
|---|---|---|
| Device | Android 16 (API 36) AOSP ATD system image, x86_64, display 2560x1600 at density 2 | Google Pixel 7 Pro, GS201 SoC, Mali-G710, display 2340x1080 at 120 Hz |
| System | AOSP | Android 17 (API 37), GrapheneOS |
| WebView | `com.android.webview` 133.0.6943.137 | Vanadium 159.0.8154.112 (`app.vanadium.webview`) |
| DRM | `MediaDrm` without Widevine | Widevine L1 device |
| Kodi | debug APK, x86_64 | debug APK, arm64-v8a |

Which code the tables ran on:
- **"This tree".** The Android, shared web view, web player and HbbTV code as it is here.
- **"With the page layer".** The Android code as it is here, apart from the media session and `PrepareEngine()` and `AwaitEngine()` taking a cancel event; with a page's console and `alert()` forwarded to Kodi's log and page addresses logged; without `Cache-Control: no-store` for a resource answer; without text entry (Kodi's keyboard, the letter-key check, the text field reports); with shared web view, web player and HbbTV code of another revision.
- **"With text entry".** The same, with text entry.
- **"With the backend's own window".** Builds in which the backend made the page's window itself, without the window system's page layer, with shared code of other revisions. All phone runs used such builds.

**This tree**, on the emulator:

| Check | Result |
|---|---|
| Web app with a 1280x720 viewport | placed at 0,80 2560x1440; with a logical display size of 1280x800, placed again at 0,40 1280x720; taps reach the mapped points of the page |
| Keys through the page layer's window | DPAD_DOWN reaches the page as ArrowDown; K goes to Kodi's keymap |
| OK and Back | in a web app, Enter and Escape; in an HbbTV application, Enter and the HbbTV back key; the same through JSON-RPC `Input.Select` and `Input.Back` |
| A keyboard's Home key in a web app | reaches the page as Home; Kodi stays in the web app |
| HbbTV through `PVR.HbbTVLaunch()`, and by the red key on IPTV Simple Client channels with an XML AIT | the application shows in the page layer; a broadband application's clip plays while the broadcast is suspended |
| A web app with `<hbbtv/>`, opened from "Web apps" and by the red key | both open the same storage profile and see each other's cookies and local storage |
| Storage profiles | each keeps its own data, also across a restart of Kodi; "Clear HbbTV application data" clears only the HbbTV applications' profiles |
| System Home with a web app open, its page playing no media | the web app keeps running; on return its page shows |
| Quit with a view open | the process ended after 2.9 s; no ANR, fatal signal or leaked window |

**With the page layer**, on the emulator:

| Check | Result |
|---|---|
| Web app with a 1280x720 viewport | laid out at 1280x720, placed at 0,80 2560x1440; with Stretch 4:3 at 213,0 2133x1600, deformed; taps reach the mapped points of the page |
| Muted video in a web app | plays |
| Logical display size 1280x800 (`wm size`) with the view open | placed again at 0,40 1280x720; a tap at the center reaches the page's center |
| HbbTV application with its own video, on a channel with an AIT | shown with its video, which the WebView draws; Kodi's video OSD and a notification show above the page |
| Back in that application | kept by the application, which takes it as its own back key |
| Home with the channel and its application open | Kodi stops playback in the background, so the view closes; on return, Kodi's Home shows |
| Keys through the page layer's window | DPAD_DOWN reaches the page as ArrowDown; K goes to Kodi's keymap; a long Back reaches the page as Escape; a held select that turned out to be Kodi's went to Kodi on its release |
| Web app with a 3840x2160 viewport | the layout box grows and the zoom follows it |
| Web app without a viewport | laid out at 2560x1600 |
| Quit with a view open | the process ended after 3 s; no ANR, fatal signal or leaked window |

**With text entry**, on the emulator:
- The emulator has a keyboard with letter keys, so OK on a field went to the page.
- In a test build that took no keyboard to be attached, OK on a field opened Kodi's keyboard in the top layer. Keys typed through it reached the field, a low field scrolled into view, and Back closed the keyboard.
- Without that test change, a key typed into Kodi's keyboard over a page arrived as its character and appeared in the field.
- On a build in which a tap on a field also opened Kodi's keyboard, the tap raised the WebView's own keyboard as well.

**With the backend's own window**, on the emulator:

| Check | Result |
|---|---|
| Frame callback, Kodi restarted with warm-up, two views opened and closed | with the callback on its own thread and the views on the UI thread: 530 frames in 8.8 s, no gap longer than two frame periods at 60 Hz. With the callback on the UI thread: 5 such gaps, up to 165 ms |
| Renderer processes, six web apps of six storage profiles | each view starts one renderer, which ends when the view closes; none left at the quit |
| `window.close()` | leaves while the session history has one entry; with more, Chromium refuses and the page stays |
| Content filter | the matching load is blocked (403) and the matching element hidden |
| Storage profiles and their clear, HbbTV applications of two profiles | no cookies or local storage shared; a clear deletes a profile not loaded and the browsing data of a loaded one |
| Encrypted media in an http page | not offered: the page is not a secure context |

**With the backend's own window**, on the phone:

| Check | Result |
|---|---|
| Key systems offered to pages | Widevine at `SW_SECURE_CRYPTO` only, and ClearKey. The hardware levels, `SW_SECURE_DECODE` and persistent licenses are refused. The Vanadium browser on the same phone offers every level |
| Widevine web app (Shaka Player demo stream) | the license is granted and the stream plays to its end, at L3; with encrypted media off, it is withheld |
| YouTube TV | plays with encrypted media on; with it off, YouTube reports an unsupported format |
| A broadcaster's web app with Widevine | the license is granted and the SD rendition plays. In 4 of 10 runs the HD key turned output-restricted about 6.2 s after it was usable, and the site's player kept its loading screen over the playing video |
| The same broadcaster's HbbTV application, over a test channel of IPTV Simple Client | clear on-demand video plays; protected video fails with "Unknown DRM system", as the application asks for PlayReady |
| A media key | one keydown and one keyup in the page |
| Back | Escape in the page |
| Touch | taps reach the mapped points of the page |
| Page media playing | Kodi keeps the screen on |
| Home with a channel and its HbbTV application open | the view closes; on return, no crash |
| Quit with a view open | the process ended after 3.8 s; no ANR |
| Page placement under Kodi's view settings (Normal, Stretch 4:3, Custom with pixel ratio and vertical shift) | taps land within 1 CSS pixel of the mapped point. The view mode list offers no Zoom |
| Web OSD | Back, Forward and Reload work, and its title and URL follow the page |
| Home | "Web apps" lists the enabled web apps and runs them |
| Frame callback thread | runs at nice -10; frame gaps not measured, as the system offers no tracing |
| Page audio | not under Kodi's mute |

**Not verified:**
- the checks of the other tables with the code as it is here;
- the media session's state and its Play and Pause buttons for a page;
- Kodi's unit tests on Android;
- the page layer on hardware, and with the page layer: encrypted media, content filtering, storage profiles on hardware and renderer processes;
- frame pacing with a page on hardware;
- Android TV devices and their remotes, HDMI-CEC, and HbbTV from a broadcast tuner;
- Google's WebView on hardware, and Widevine above L3 for pages;
- devices with OpenGL ES 2 only, and WebViews without the features of [section 3](#3-runtime-requirements);
- a device without a WebView;
- the armeabi-v7a and x86 builds;
- HDR output with a page;
- a real display mode change with a page shown: the emulator changes only the logical display size;
- mouse input, IME composition and more than one display.

**[back to top](#table-of-contents)**

## 6. Known limitations and open problems
**Observed in runs:**
- **Widevine at L3.** On the phone, pages get Widevine at `SW_SECURE_CRYPTO` only, though the device has L1 and the browser of the same WebView code offers every level. Titles that require hardware security or HDCP refuse. Whether the WebView offers apps no hardware-secure Widevine, or Kodi's embedding causes it, is not established.
- **Late output restriction.** On the phone, the restriction of an HD key was sometimes reported about 6.2 s after the key turned usable, and otherwise before playback. Why is not established.
- **PlayReady.** HbbTV applications that ask for PlayReady fail: of the platform's DRM systems, the WebView offers pages Widevine only.
- **Encrypted media over http.** A page served over http is not a secure context and gets no key systems, so an HbbTV application served over http cannot play protected video.
- **`window.close()`.** Chromium closes only a window whose session history has one entry. A page with more cannot leave by itself; YouTube TV's exit is refused that way.
- **Renderer processes.** On the phone, each web app's renderer stayed alive after its view closed, until Kodi quit. The emulator ended each with its view. The cause is not established.
- **Page audio** is out of reach of Kodi's volume and mute.
- **`devicePixelRatio`** is the display density, as the WebView exposes no page zoom control. It does not match the scale a page is drawn at.
- **Background.** Going to the background, Kodi stops playback that cannot pause and pauses video (`CXBMCApp::onStop()`). A web app whose page plays no media keeps running behind the system's Home; an HbbTV application over a live channel closes when Kodi stops the channel. A web app whose page plays media has not been tried in the background.
- **Storage clears.** On the emulator, a clear deleted a WebView profile no view had used in Kodi's process. A profile a view has used stays loaded until the process ends and cannot be deleted; of such a profile, a clear deletes the browsing data.

**Found by reading the code, not run:**
- **Order of a new document and the player page.** The HbbTV polyfill's player frame can call Kodi once the backend has reported the application's document (`onPageStarted()`). Whether the WebView always does so before it asks for the player page (`shouldInterceptRequest()`, on another thread) is not established. Where it does not, the player frame's calls are refused and the application's own video may not start.
- **What the WebView stores of an HbbTV application.** Kodi serves the bridge's player page with `Cache-Control: no-store`, and the application's document, which Kodi hands to the WebView together with the polyfill, without it. Whether the WebView's cache directory holds either after an application ran has not been looked at on a device.
- **Cancel ignored.** `PrepareEngine()` with a cancel event, as the PVR manager's start calls it, waits until the warm-up on the UI thread has run, without watching the event.
- **Page requests hold the UI thread.** While Kodi answers a page's request, the views and the page layer's window handle no input.
- **Top layer.** The capabilities claim an OpenGL top layer whatever the OpenGL ES version. Below version 3 the GUI meant to show above a page renders below it.
- **Document addresses in the debug log.** With debug logging on, the URL of a document an HbbTV application navigates to appears in `kodi.log`, in the line Kodi's network code logs for every request it makes.
- **Script dialogs.** `alert()` is accepted without being shown. `prompt()` calls other than Kodi's page requests are canceled. `confirm()` and leave-page prompts are left to the WebView's own handling, which has not been run.
- **Accessibility.** The views expose no accessibility tree to the system.
- **Touch while the page takes the pointer.** The page layer's window takes every touch on the display, also outside the page.

**[back to top](#table-of-contents)**

## 7. Next steps
1. **Build the code as it is here for Android** and repeat the checks of [section 5](#5-what-was-verified) on the emulator, then on hardware, with the media session's state and buttons.
2. **Frame pacing on hardware**, on a device that allows tracing (a debug build of the system, or an Android TV device): Choreographer frame gaps at Home, while a view opens and while it shows.
3. **Widevine levels.** Run the same key system checks in Google's WebView and in another WebView-based app, to tell the WebView's policy from Kodi's embedding.
4. **Renderer processes.** On the phone, check after a close whether Kodi's process still binds the renderer, and whether reopening the same web app reuses it.
5. **Android TV.** Remotes, HDMI-CEC keys and a display mode change with a page shown.
6. **The cancel event** of `PrepareEngine()`.
7. **OpenGL ES 2.** Decide how a page shows where the top layer cannot start.

**[back to top](#table-of-contents)**
