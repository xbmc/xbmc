![Kodi Logo](../resources/banner_slim.png)

# Web views on macOS
This document describes how Kodi shows web pages on macOS through WKWebView, the web view of Apple's WebKit framework. It covers how the backend and the page layer work, how to build and run them, what has been verified and on what, and what is still open. It is written for Kodi developers working on macOS and for anyone who takes this code further. The web view layer that all platforms share is described in the **[web view design](../design/web-views/README.md)**, and HbbTV in the **[HbbTV design](../design/hbbtv/README.md)**. The contract every engine meets is described in the **[engine contract](README.Engine.md)**.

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

Both open *web views* through `CWebViewManager` (`xbmc/web`), which hands them to the platform's backend behind `IWebBackend`. On macOS that backend is `CWebBackendOSX`, which runs WKWebView. The window system shows a view's page in a *page layer*, `CPageLayersOSX`.

**[back to top](#table-of-contents)**

### 1.1. Engine and process model
- **Engine.** WKWebView of the WebKit framework that is part of macOS. Kodi links it (`-framework WebKit`) and ships no engine of its own. Kodi calls WebKit's Objective-C API directly; there is no protocol of Kodi's own in between. The backend names its engine `AppleWebKit/605.1.15 (KHTML, like Gecko)`, which goes into the user agent of HbbTV applications.
- **Engine add-on.** The backend's engine add-on is `webengine.kodi.builtin.wkwebview`, a system add-on that names no program and is the default of the setting `web.engine`. With the add-on disabled, Kodi starts no web view backend.
- **Processes.** WKWebView is an AppKit view in Kodi's process. WebKit runs the pages in web content processes of its own. All views share one `WKProcessPool`.
- **Threads.** The backend uses WebKit on the main thread only. Kodi's calls that act on views or filters (`OpenView()`, `LoadUrl()`, `SetViewVisible()` and the others) are handed to the main thread and not waited for; only `Stop()` runs to its end on the main thread before it returns. Apart from the calls for keys and held keys (`OnViewKey()`, `OnViewKeyHeld()`), which run at once on the main thread, the backend calls Kodi back (`IWebBackendObserver`) outside the main thread, one call at a time and in order, so that Kodi may block in those calls.
- **Start and stop.** `Start()` only takes the observer; there is no engine to start. `PrepareEngine()` makes a hidden WKWebView in the shared process pool and loads an empty document into it, so that a web content process is running before the first view opens. Nothing waits for it, and `AwaitEngine()` returns at once. With HbbTV enabled, Kodi calls `PrepareEngine()` when the PVR manager starts and when a channel signals applications. `Stop()` closes every view and drops the hidden one.
- **Storage profiles.** From macOS 14 on, each storage profile of a view is a `WKWebsiteDataStore` of its own, named by a UUID made of a key that differs between Kodi profiles (`StorageProfileKey()`). WebKit keeps these stores itself, outside the Kodi profile. Before macOS 14 all views use WebKit's default data store.
- **Opening a view.** A view is reported created once its content filters are attached, so that its first page loads with them.
- **Page setup.**
  - Pages start their media without a user gesture.
  - From macOS 11.3 on, WebKit's upgrade of known hosts to HTTPS is off, so pages served over http load over http.
  - A transparent view draws no background of its own.
  - Kodi's log holds Kodi's own facts about a view. A page's console output, its errors and its addresses stay in WebKit; the backend does not make its views inspectable (`WKWebView.inspectable`), so Safari's Web Inspector does not attach to them. `alert()` is accepted at once, without being shown. With debug logging on, the URL of a document an HbbTV application navigates to appears in `kodi.log`, in the line Kodi's network code logs for every request it makes.
  - The view's URL, title and history state are reported to Kodi as they change. WebKit's `webViewDidClose:` reaches Kodi as `OnViewExit()`.
- **Requests.**
  - A page's requests to Kodi arrive as `window.prompt()` calls carrying the owner's marker. Every other `prompt()` is answered as canceled.
  - Main-frame documents an owner takes over are asked for on the navigation response, for responses whose type WebKit cannot show. The request carries the cookies of the view's data store for that URL. The cookies a supplied document sets go into the data store before the document loads.
  - Each scheme the owner names (`orb`, for HbbTV applications) gets a `WKURLSchemeHandler`. Kodi's answer goes out with status 200 and its content type; a refused resource fails as a missing file.
  - Content filters are WebKit content rule lists. Each list is compiled once, kept in WebKit's rule list store under a name made of a SHA-256 of its rules, and the store's older versions of it are removed.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.2. How a page reaches the screen
macOS has one window system in this tree, the native Cocoa one with OpenGL (`CWinSystemOSXGL`). There is no SDL window system for macOS. Kodi renders into the OpenGL view of its window.

- **Capabilities.** `CPageLayersOSX::GetCaps()` returns fixed values: the layers take native views of kind `NSVIEW`, no buffers, use no display planes, never show a page's video on Kodi's video layer, and have an OpenGL top layer. `CWinSystemOSX` makes its `CPageLayersOSX` in its constructor, so these capabilities are the same from before Kodi's window is created for as long as the window system exists, through every page shown, hidden or closed. A layer itself needs Kodi's window: without it `CreatePageLayer()` gives none. Of the page layers the web view manager reads only these capabilities (`CWinSystemBase::GetPageLayerCaps()`) and asks for layers (`CreatePageLayer()`): views open because the layers take the backend's `NSVIEW`, and Kodi's video layer is never offered to a page.
- **The page window.** Each page layer shows its page in a window of its own, a borderless, transparent window without shadow.
  - **Where.** It is a child window of Kodi's window, ordered above it, and covers Kodi's content area. `CWinSystemOSX::CreatePageLayer()` gives the layer Kodi's window as the parent.
  - **When.** The web view manager asks for a page layer when a view is shown (`CWebViewManager::SetViewVisible()`) and shows the layer at once. The layer makes its window on the main thread when it is first shown or first given the page's view, whichever comes first. The window goes when its view hides or closes, with the layer. While no page shows, no page window exists, and Kodi's GUI renders into Kodi's window as it does without web views.
  - **Why there.** In Kodi's web views a backend only hands over what draws the page, here its WKWebView, and the window system decides how a page reaches the screen, on every platform. On macOS it also holds what the page window needs: Kodi's window as the parent, the input of Kodi's view, which it offers to the page, and the GUI rendering it redirects into the top layer. A window above Kodi's window puts the page above the video Kodi draws, and Kodi's GUI above the page goes into the same page window, above the page. While the layer is shown its window is the key window, so that the page is active and shows its focus.
- **Its contents.** The page window holds the *slot*, the view that holds the page's WKWebView, and above it the *top layer view*, which shows the part of Kodi's GUI that goes above the page and leaves pointer input to the page beneath.
- **Order.** From bottom to top:
  - Kodi's window, with the video and Kodi's media window (full-screen video, visualization or the web player's window);
  - the page;
  - the top layer view, with the GUI above the page: dialogs, the OSD, the web OSD.

  An HbbTV application's page is transparent and lies above the broadcast video. A web app's page takes the place of the video.
- **Placement.**
  - The manager gives the layer the page's place on the screen in screen pixels, and the layer scales it onto the window.
  - The page is laid out at the largest size of its viewport's aspect ratio that fits the window, or at the window's size where it names no viewport (`PageLayoutSize()`), and the slot scales it onto its place (`PageFrame()`). Kodi's view settings therefore act on a page as on a video.
  - A web app that names a viewport (`<viewport width="..." height="..."/>`) is zoomed so that the viewport fills the laid-out size. The zoom uses WKWebView's `pageZoom`, which exists from macOS 11 on.
  - HbbTV applications are fitted the same way, to the 1280x720 application plane unless their web app names a viewport.
  - Until a layer lays it out, a view has the size of its viewport, or of the main screen.
- **Rendering the GUI above a page.** While a layer is shown it takes Kodi's GUI above the page (`CWinSystemOSX::SetTopLayerSink()`). Everything but Kodi's media window then renders into an offscreen OpenGL layer. At each present of a frame in which the GUI drew, that layer is copied into one of two 8-bit BGRA IOSurfaces in turn, and the surface becomes the contents of the top layer view on the main thread. Once no layer is shown, the GUI renders into Kodi's window again and the offscreen layer and its surfaces are released.
- **Windowed and full screen.** Kodi's full screen on macOS is the Cocoa native full screen. The page window takes the screen rectangle of Kodi's content view, in a window and in full screen alike, and takes it again whenever Kodi's window is resized.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.3. Input
This section is read from the code; none of it has run ([section 5](#5-what-was-verified)).

- **Focus.** While a page is shown, its window is the key window and Kodi's window is not. Kodi then takes itself as unfocused (`windowDidResignKey:` in `WindowControllerMacOS.mm`):
  - keys keep reaching Kodi's input, those the page window passes on included; this relies on AppKit telling Kodi's window that it resigned key before telling the page window that it became key, which no run has confirmed;
  - Kodi's own mouse input (`CInputManager::ProcessMouse()`) and game controller buttons (`CPeripheralJoystick`) do not act, pointer input the page declines included;
  - the media key tap is off unless a player plays (`CHotKeyController::OnGUIEvent()`).

  When the layer hides, Kodi's window becomes the key window again if the page window was.
- **Keyboard.**
  - The page window passes every key through its input path, also those AppKit would offer as key equivalents first.
  - Key events that reach Kodi's own view are offered to the shown page first as well.
  - For each key the backend asks, through the web view manager, the key router of the view's owner (the web player or the HbbTV application) whether it belongs to the page or to Kodi, or is to be held until its release or until it counts as held (250 ms).
  - A key for the page goes into the WKWebView as the original key event, so that the page takes it as trusted. A key for Kodi goes into Kodi's input (`CWinSystemOSX::SendInputEvent()`).
  - In an HbbTV application only the keys its key set asks for go to it: the arrows, Enter and the digits as the original key events, the others as HbbTV key events by script. On a keyboard, r, g, y and b stand for the color keys and Backspace for Back. While a text field of the page has the focus, the keys that type go to it as the original key events. Every other key stays with Kodi.
- **Remotes.** Keys of a remote reach Kodi as actions: from HDMI-CEC, JSON-RPC `Input.*`, the event server, and UPnP's play and pause. The owner's key router decides which of them go to the page.
  - **HbbTV applications**, from a channel or as a web app with `<hbbtv/>`: as far as its key set asks for them, the arrows, OK and the digits go to the page as key events the backend makes (`IWebBackend::SendKey()`), and Back, the color keys and play, pause, play/pause, stop, rewind and fast forward go to the application as HbbTV key events by script (`CPVRGUIHbbTVKeyPolicy::DeliverKey()`). Page up and page down stay with Kodi. HbbTV's remote keys dialog sends its keys by script as well.
  - **Web apps** without `<hbbtv/>`: the backend makes key events for the arrows, OK as Return, Back as Escape, page up and page down, and the digits (`MacKeyOf()`). The web player gives the page the color and media keys too (`CWebPlayer::PageWantsKey()`), and the backend makes no key event for them.
- **Mac media keys.** The play/pause, rewind, fast forward, next and previous keys of a Mac keyboard are Kodi's player actions (`MediaKeys.mm`). They are not marked as input, so they do not reach a page.
- **Pointer.**
  - Kodi's window receives pointer input while the page does not. Mouse buttons, moves, drags and the wheel of Kodi's view are offered to the shown page first.
  - While the view's owner gives the page an area for pointer input, the page takes each such event: from then on the page window takes pointer input itself, trackpad gestures included. Once the page declines one, pointer input goes to Kodi's window again.
  - Pointer input the page takes counts as activity for Kodi.
- **Text.** In a web app, Kodi's keyboard does not open for a page's text field: a Mac is taken to have a keyboard with letter keys, which types into the page directly. An HbbTV application that asks for a keyboard gets Kodi's, whose text goes into the focused field by script.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.4. Audio, video and DRM
- **Media.** WebKit decodes a page's audio and video itself and draws the video into the page. It plays the audio through the macOS audio mixer, beside Kodi's audio output and out of reach of Kodi's volume and mute. The backend offers pages neither Kodi's video layer nor Kodi's audio engine.
- **Under HbbTV.** The video below an HbbTV application is Kodi's own playback of the channel.
- **Media state.** A document-start script reports the state of a page's media to Kodi: video, audio, playing or paused. The web player takes that state as its own playback state.
- **Pause requests.** The backend has no request to pause a page's media (`IWebBackend::SetViewMediaPaused()`), so HDMI-CEC's pause on deactivation leaves the page as it is. A UPnP control point's play and pause go to a web app's page as its play/pause key ([section 1.3](#13-input)): a web app with `<hbbtv/>` gets it by script if its key set asks for it, a web app without `<hbbtv/>` does not get it.
- **Key systems.** The backend offers the platform's key systems (`PLATFORM_KEY_SYSTEMS`) but names none itself. A script of the web view manager therefore asks each main-frame document's `requestMediaKeySystemAccess()` for Widevine, PlayReady, WisePlay, FairPlay (`com.apple.fps`) and ClearKey, and tells Kodi which were granted.
- **CDMs.** Kodi hands WebKit no CDM. Which key systems WKWebView grants in a macOS app is WebKit's decision and has not been established here.
- **HbbTV and DRM.** HbbTV applications get key systems only while "Allow DRM-protected video" is on.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.5. Source files

| Part | Files |
|---|---|
| Backend, `CreateWebBackend()` | `xbmc/platform/darwin/osx/WebBackendOSX.h`, `WebBackendOSX.mm` |
| Page layers and their windows | `xbmc/windowing/osx/PageLayerOSX.h`, `PageLayerOSX.mm` |
| Window system hooks | `xbmc/windowing/osx/WinSystemOSX.h`, `WinSystemOSX.mm`, `WinEventsOSX.h`, `WinEventsOSX.mm`, `WinEventsOSXImpl.mm` |
| Top layer | `xbmc/windowing/osx/OpenGL/WinSystemOSXGL.h`, `WinSystemOSXGL.mm`, `xbmc/rendering/TopLayerGL.h`, `TopLayerGL.cpp` |
| Tests | `xbmc/windowing/test/TestPageLayerOSX.cpp` |
| Build and bundle | `cmake/scripts/osx/ArchSetup.cmake`, `xbmc/platform/darwin/osx/Info.plist.in` |
| HbbTV polyfill | `cmake/scripts/common/HbbTVPolyfill.cmake`, `tools/depends/target/orb-polyfill` |

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

## 2. Build
Kodi for macOS is built as **[docs/README.macOS.md](../README.macOS.md)** describes: the dependencies with `tools/depends`, then Kodi with the CMake toolchain file that `tools/depends` generates. The web view adds no library to `tools/depends` and no CMake option.

Every macOS build has the backend:
- `cmake/scripts/osx/ArchSetup.cmake` defines `HAS_WEB_BACKEND` and links `-framework WebKit`. The backend, the page layers, the top layer, the web player and the web OSD are compiled.
- The HbbTV polyfill is downloaded and assembled by CMake into `system/hbbtv` in the build directory. It is ORB at the commit pinned in `tools/depends/target/orb-polyfill/ORB-POLYFILL-VERSION`, with Kodi's patches. The archive goes to `TARBALL_DIR`, as Kodi's other downloaded build dependencies do; a build without network access needs it there.
- `Info.plist.in` sets `NSAllowsArbitraryLoadsInWebContent` under `NSAppTransportSecurity`, so that pages served over plain http load in web views.

The entitlements of the app bundle (`tools/darwin/packaging/osx/Kodi.entitlements.in`) are unchanged by the web view.

After each build of the `kodi` target, `CopyRootFiles-osx.command` copies the build directory's `system` folder into the app bundle, `system/hbbtv` with it: a built `Kodi.app` has the polyfill's files in `Contents/Resources/Kodi/system/hbbtv`.

`kodi-test` includes `TestPageLayerOSX`, which runs on macOS only.

**[back to top](#table-of-contents)**

## 3. Runtime requirements
- **macOS as Kodi itself needs it.** WebKit is part of macOS, and Kodi needs nothing else for web views. The dependencies are built for macOS 10.15 or later on Intel and macOS 11 or later on Apple silicon (`tools/depends/configure.ac`).
- **Features that need a later macOS:**
  - **macOS 11** for the zoom of a page to its viewport. On macOS 10.15 a web app's viewport is laid out at the size the layer gives it, unzoomed.
  - **macOS 11.3** for turning off the HTTPS upgrade of known hosts. Before it, WebKit's default applies.
  - **macOS 14** for storage profiles (`STORAGE_PROFILES`). Before it, all views share WebKit's default data store, and a storage clear is reported done at once without removing anything, as nothing belongs to the profile alone.

Kodi always creates the backend on macOS. There is no state in which macOS lacks the engine, and no check for one at start.

**[back to top](#table-of-contents)**

## 4. Using it
**Web apps.** Kodi ships no web app. Estuary's Home has a "Web apps" item that lists the web apps; Estuary's skin settings can hide it. A web app plays as a page in the web player, full screen. The web OSD offers navigation above the page.

**HbbTV.** HbbTV needs a PVR add-on that delivers a channel's Application Information Table. It can do so as a stream of type `PVR_CODEC_TYPE_AIT`, or as the URL of an XML AIT in the stream property `PVR_STREAM_PROPERTY_AITURL` (`aiturl`). The settings are in **Settings > PVR & Live TV > Playback > HbbTV**:

| Setting | Default | On macOS |
|---|---|---|
| Enable HbbTV applications | off | shown |
| Start HbbTV applications automatically | off | shown |
| Content filter lists | `easyprivacy` | shown |
| Allow DRM-protected video | on | shown, as the backend offers the platform's key systems |
| Allow software decoding | off | hidden, the backend offers no choice |
| Clear HbbTV application data | action | shown from the Advanced settings level |

The **[HbbTV design](../design/hbbtv/README.md)** describes how an application starts (the red key, the OSD button, `PVR.HbbTVLaunch()`) and how keys are shared between the application and Kodi. [Section 1.3](#13-input) says which keys of a remote reach a page on macOS.

**HbbTV web apps.** A web app whose manifest has an `<hbbtv/>` element runs its page as an HbbTV application. It uses the same bridge and polyfill, without a channel.

**[back to top](#table-of-contents)**

## 5. What was verified
Nothing of the web view code has run on macOS: no Kodi was started there and no page was shown. Every macOS result is a build and a run of Kodi's unit tests in a virtual machine:

| Item | Setup |
|---|---|
| Operating system | macOS 26, x86_64, in a QEMU virtual machine |
| Graphics and display | no GPU, no display in use; the tests make no window |
| Virtual CPUs and memory | 8 virtual CPUs; 16 GiB, and 12 GiB for the last eleven runs |
| Toolchain | Command Line Tools without the Xcode app: macOS SDK 26.5, Apple clang 21 |
| Build | `tools/depends` configured with `--host=x86_64-apple-darwin --with-platform=macos`; Kodi generated with `GEN=Ninja` and built with Ninja: Kodi and `kodi-test` |

**Results.** The last build has this tree's macOS and shared code, as "Which code ran" below says:
- Kodi (`Kodi.app`) and `kodi-test` built without errors, and the macOS files of the web views (`WebBackendOSX.mm`, `PageLayerOSX.mm`, `WinEventsOSXImpl.mm`, `WinSystemOSX.mm`, `WinSystemOSXGL.mm`) without warnings.
- A full `kodi-test` run: 8287 tests, 8208 passed, 79 skipped, none failed. The web views' own suites, run alone: 553 tests from 67 suites, all passed, `TestPageLayerOSX.*` (7) and `TestWinSystemPageLayer.*` (3) among them.
- The app bundle holds `system/hbbtv` (section 2).
- Earlier builds of other states of this code: Kodi and `kodi-test` built in each, and full `kodi-test` runs passed, with 7972 tests passed and 79 skipped, 7990 or 7994 passed, depending on the build. Of those twelve full runs, the last ten in a row passed; one before them ended in a segmentation fault ([section 6](#6-known-limitations-and-open-problems)).

The `TestPageLayerOSX` tests check the layers' capabilities, that no layer is made for buffers or without Kodi's window, and the layout and placement arithmetic. They make no window.

**Which code ran.** The last build has the macOS sources and the shared web view, web player and HbbTV code as they are here; it differs from this tree only in files for Linux and in these notes. Its dependencies came from an earlier build of `tools/depends`. The earlier builds had older states of the macOS and the shared code.

**Not verified:**
- anything at run time, and so:
  - a page in the page window, and its place above Kodi's window, in a window and in full screen;
  - Kodi's GUI in the top layer above a page, and the first top layer picture after a page shows;
  - keys and pointer input through the page window, the hand-over of pointer input between Kodi's window and the page window, and the pointer's cursor while the page takes it;
  - WKWebView scaled by its slot, and a page's zoom to its viewport;
  - the first layout of a page without a viewport before it is shown;
  - storage profiles, storage clears and content filters;
  - page audio, video and the media state;
  - which key systems WKWebView grants, FairPlay included;
  - HbbTV, from a live channel or as a web app;
- a GPU, a real Mac, and more than one display;
- Apple silicon, macOS releases other than the one above, and builds with Xcode.

**[back to top](#table-of-contents)**

## 6. Known limitations and open problems
**Observed in runs:**
- **One crash of `kodi-test`.** One full run of the last thirteen ended in a segmentation fault. It came within a stretch of Kodi's own tests that the web view code does not change, and those tests passed 200 repeats on their own. The debugger was refused in the virtual machine and no crash report was written. The cause is not established.

**Found by reading the code, not run:**
- **Order of a new document and the player page.** The HbbTV polyfill's player frame can call Kodi once the backend has reported the application's document (`didCommitNavigation`). Whether WebKit always does so before it asks for the player page (`startURLSchemeTask`) is not established. Where it does not, the player frame's calls are refused and the application's own video may not start.
- **Kodi's mouse and controllers while a page shows.** Kodi takes itself as unfocused while the page window is key, so its mouse input and game controller buttons do not act, also on the web OSD and the dialogs above the page.
- **Color and media keys in web apps.** In a web app without `<hbbtv/>`, the color, play, pause, play/pause, stop, rewind and fast forward keys of a remote go to the page, which the backend cannot send them to (`MacKeyOf()` has no key for them): they reach neither the page nor Kodi. A UPnP control point's play and pause, which arrive as the play/pause key, do the same.
- **Back is Escape** in a web app without `<hbbtv/>`.
- **Pointer area.** The backend uses only whether the owner gives the page an area for pointer input, not the area itself. While there is one, the page takes the pointer input of all of Kodi's window.
- **No pause request.** HDMI-CEC cannot pause a page's media.
- **Page audio** is out of reach of Kodi's volume and mute.
- **Kodi's keyboard** does not open for a web app's text field, also on a Mac with no keyboard attached.
- **Before macOS 11** a web app's viewport is not zoomed to the size the layer lays it out at. **Before macOS 14** all views share one data store, and a storage clear removes nothing.
- **Web content process exit.** The backend has no handler for the end of a web content process, so a view whose process ended is neither reported nor replaced.

**[back to top](#table-of-contents)**

## 7. Next steps
1. **Build on Apple silicon and with Xcode** and run `kodi-test`.
2. **Settle the `kodi-test` crash** of [section 6](#6-known-limitations-and-open-problems): repeated full runs that name the crashing test, then a build with AddressSanitizer.
3. **A first run on a Mac with a display:**
   - open a web app: the page shows above Kodi's window, in a window and in full screen, and follows a resize;
   - open the web OSD: it shows above the page;
   - keys from the keyboard and through JSON-RPC `Input.*` reach the page, and those the key router keeps reach Kodi;
   - in an HbbTV application, Back, the color and the media keys arrive as HbbTV key events;
   - a click in the page reaches it, and pointer input goes back to Kodi once the page declines it; the cursor in both;
   - Kodi's mouse and a game controller on the web OSD and on dialogs while a page shows;
   - a web app with a viewport, under Kodi's view modes;
   - storage profiles of two web apps, on macOS 14 or later, and a storage clear.
4. **Media and DRM.** Play audio and video in a page; record which key systems the probe finds, FairPlay among them.
5. **HbbTV** from a live channel through a PVR add-on, with the remote keys dialog.
6. **Keys in web apps.** Send the color and media keys to the page of a web app without `<hbbtv/>`, or leave them to Kodi; the play/pause key also serves UPnP.
7. **Kodi's focus while a page shows**, so that Kodi's mouse and game controllers act on the GUI above the page.
8. **Pointer area.** Give the page only the pointer input inside the owner's area.
9. **Pause requests** (`SetViewMediaPaused()`), for HDMI-CEC.
10. **Recovery** after a web content process ends: report the view unavailable, or replace it.

**[back to top](#table-of-contents)**
