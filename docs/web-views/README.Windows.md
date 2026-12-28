![Kodi Logo](../resources/banner_slim.png)

# Web views on Windows
This document describes how Kodi shows web pages on Windows desktop through Microsoft Edge WebView2. It covers how the backend works, how to build and run it, what has been verified and on what, and what is still open. It is written for Kodi developers working on Windows and for anyone who takes this code further. The web view layer that all platforms share is described in the **[web view design](../design/web-views/README.md)**, and HbbTV in the **[HbbTV design](../design/hbbtv/README.md)**. The contract every engine meets is described in the **[engine contract](README.Engine.md)**.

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

Both open *web views* through `CWebViewManager` (`xbmc/web`), which hands them to the platform's backend behind `IWebBackend`. On Windows desktop that backend is `CWebBackendWin32`, which runs Microsoft Edge WebView2.

**[back to top](#table-of-contents)**

### 1.1. Engine and process model
- **Engine.** The backend uses the Evergreen WebView2 runtime installed on the machine. It loads `WebView2Loader.dll` by name, which Windows finds first beside `kodi.exe`, where the build puts it. The loader starts the installed runtime, whose browser and renderer processes run outside Kodi's process. Kodi calls WebView2's COM API directly; there is no protocol of Kodi's own in between.
- **Engine add-on.** The backend's engine add-on is `webengine.kodi.builtin.webview2`, a system add-on that names no program and is the default of the setting `web.engine`. With the add-on disabled, Kodi starts no web view backend.
- **One engine for all views.** All views share one WebView2 environment, and so one browser process.
  - Its user data lives in `special://profile/webview2/` of the Kodi profile in use.
  - Each storage profile of a view is a WebView2 profile, named by a key that differs between Kodi profiles.
  - Each view is a WebView2 composition controller on Kodi's window.
- **Threads.** Kodi's main thread is a multithreaded apartment, so the backend runs WebView2 on a thread of its own: a single-threaded apartment with a message-only window. The backend calls Kodi back (`IWebBackendObserver`) on a second thread of its own, in order, so that Kodi may block in those calls. The key router's decision for each key is taken at once, on Kodi's thread.
- **Waits.** Kodi's waits for work on the WebView2 thread (`Run()`, which `StopEngine()` uses) and for the browser process to exit use `MsgWaitForMultipleObjectsEx()` with `QS_SENDMESSAGE`. They take the messages sent to them while they wait. A view's window is a child of Kodi's window, and WebView2 closes it through Kodi's thread. A wait that does not take sent messages therefore deadlocks Kodi's exit while a view is open.
- **Start and stop.** The engine starts with the first view or the first storage clear. With HbbTV enabled it starts earlier: when the PVR manager starts, and when a channel signals applications. `StopEngine()` closes the views and returns once the browser process has exited.
- **URL schemes.** WebView2 takes custom URL schemes only when its environment is created.
  - The backend then registers Kodi's own scheme (`orb`, for HbbTV applications) and every scheme a view has named so far.
  - They are registered as secure, with an authority component, so that their pages get encrypted media.
  - A view that names a scheme the running engine lacks is reported unavailable, and the engine is reported as stale, so that the next start includes the scheme.
- **Page setup.**
  - Pages start their media without a user gesture (`--autoplay-policy=no-user-gesture-required`).
  - WebView2's context menus, script dialogs, zoom control, status bar, DevTools and browser accelerator keys are off.
  - Chromium itself closes only a window whose history holds one entry. A script therefore replaces `window.close()` in the main frame with a request to leave, which Kodi gets as `OnViewExit()`.
  - A request for a new window loads its URL in the view itself.
- **Requests.**
  - A page's requests to Kodi arrive as `window.prompt()` calls carrying the owner's marker (`ScriptDialogOpening`). Kodi takes them from frames of the main document's origin and of owned schemes, and text field reports from every frame; any other request gets an empty answer.
  - Main-frame documents an owner takes over, the resources of owned schemes and content filtering go through `WebResourceRequested`. The cookies of a document request are read from the profile's cookie manager.
  - Kodi's shared rule matcher (`CContentFilterViews`) decides each load of a scheme Kodi does not own, and a blocked load is answered with status 403.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.2. How a page reaches the screen
Kodi renders into its own swap chain on its window, with or without web views. To show a view, the web view manager asks `CWinSystemWin32DX` for a *page layer*.

- **The tree.** The first page layer makes a DirectComposition device on Kodi's Direct3D 11 device, and a target on Kodi's window. The target is created topmost, so its tree lies above what Kodi's swap chain presents.
- **Its contents.**
  - The tree holds the shown layer's container visual, into which WebView2 composes the page (`RootVisualTarget`).
  - Above it sits the *top layer*: a swap chain for composition, 8-bit BGRA with premultiplied alpha. It takes the part of Kodi's GUI that shows above the page.
- **Order.** From bottom to top:
  - Kodi's swap chain, with the video and the GUI below the page;
  - the page;
  - the top layer, with the GUI above the page: dialogs, the OSD, the web OSD.

  An HbbTV application's page is transparent and lies above the broadcast video. A web app's page takes the place of the video.
- **Placement.**
  - The page is laid out at the size of Kodi's window, and its visual is scaled onto the page's place on the screen. Kodi's view settings therefore act on a page as on a video.
  - A web app that names a viewport (`<viewport width="..." height="..."/>`) is zoomed so that the viewport fits Kodi's window, at any display scale.
  - HbbTV applications are fitted the same way, to the 1280x720 application plane unless their web app names a viewport.
  - The zoom is set again when the display scale changes.
- **Rendering the GUI above a page.** While a page shows, that part of Kodi's GUI renders into a texture. On each frame in which the GUI drew, the texture is copied to the top layer's swap chain, which is presented after Kodi has presented its own frame.
- **Commits.** The tree is committed only when something of its own changes: its visuals, the page's place, the window size or the top layer's swap chain. WebView2 commits its own visuals, and a swap chain's present needs no commit.
- **No page, no tree.** A page layer goes when its view hides or closes. Once the last one has gone, the tree and the top layer are dropped on the render thread, and Kodi's window has no DirectComposition target again. Without a page layer, the frame path only adds lock-free checks: of one atomic flag (`CPageLayersWin32::HasTree()`), and of the top layer's own state.
- **Full screen.** With "Use fullscreen window" a web app's page shows behind Kodi's windows for the whole play. Kodi does not switch to exclusive full screen while a page shows in a media window, except when it regains the focus while already exclusive; in exclusive full screen a page shows only while a media window is active, a dialog over it included. In the virtual machine, while a page layer existed over an exclusive swap chain, nothing new reached the screen ([section 6](#6-known-limitations-and-open-problems)); [section 7](#7-next-steps) has what is open. "Use fullscreen window" is on by default.
- **Lost device.** After Kodi loses its Direct3D device, the layers made before belong to the released device and never show again. `CWinSystemWin32DX::OnDXDeviceRestored()` calls `CWebViewManager::OnPageLayersLost()`, which shows the shown view again in a new page layer.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.3. Input
Kodi keeps the input focus; WebView2 never takes it.

- **Keyboard.**
  - While a view is shown, the backend sees Kodi's keyboard events before Kodi's keymaps do.
  - It asks the web view manager's key router whether each key belongs to the page or to Kodi, or is to be held until its release or until Kodi reports a long press.
  - A key for the page goes in as a trusted key event through the DevTools protocol's `Input.dispatchKeyEvent`, as a keydown and a keyup, with the text of a key that types.
- **Remotes.** Some keys reach Kodi as actions: those from HDMI-CEC, IR Server Suite, the media keys Windows sends as app commands, the event server, JSON-RPC `Input.*` and game controllers. The ones the key router gives to the page go to it through `IWebBackend::SendKey()`, as the same kind of event. The keys covered are:
  - the arrows, OK as Enter, Back as BrowserBack, page up and page down, and the digits;
  - play, pause, play/pause and stop;
  - the color, rewind and fast forward keys. Windows has no virtual key for these, so they carry the OIPF key codes 403 to 406, 412 and 417.
- **Pointer.**
  - Kodi draws the pointer.
  - Within the page's area, mouse moves, the left, right and middle buttons and the wheel go to the page through the composition controller (`SendMouseInput()`).
  - While the page takes the pointer, a press outside its area reaches neither the page nor Kodi.
- **Text.**
  - In a web app, OK on a focused text field opens Kodi's keyboard, and so does a click on the field. Kodi on Windows does not detect an attached keyboard with letter keys, so this holds with one attached too. The keyboard's confirm button is labelled by the field's enter action and does it: Go, Search and Send send Enter, Next and Previous move the focus to the next or previous text field, OK and Done send nothing.
  - Kodi's keyboard puts its text into the field by script, in the main frame and in frames of the main frame's origin.
- **Touch, pen and IME composition** do not reach the page.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.4. Audio, video and DRM
- **Media.** WebView2 decodes a page's audio and video itself and draws the video into the page. It plays the audio through the Windows audio mixer, beside Kodi's audio output and out of reach of Kodi's volume and mute. The backend offers pages neither Kodi's video layer nor Kodi's audio engine.
- **Under HbbTV.** The video below an HbbTV application is Kodi's own playback of the channel.
- **Media state.** A document-start script reports the state of a page's media to Kodi: video, audio, playing or paused. The web player takes that state as its own playback state.
- **Key systems.** The backend names the page's key systems itself:
  - Widevine (`com.widevine.alpha`), at robustness `SW_SECURE_DECODE`;
  - PlayReady (`com.microsoft.playready`), where the runs asked WebView2 for `com.microsoft.playready.recommendation`;
  - ClearKey.

  It does not ask WebView2 for them. Once a page has asked WebView2 for PlayReady, WebView2 refuses PlayReady to every later document of its browser process.
- **CDMs.** Kodi hands WebView2 no CDM. The CDMs are those of WebView2 and Windows; PlayReady runs through Media Foundation.
- **HbbTV and DRM.** HbbTV applications get key systems only while "Allow DRM-protected video" is on.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.5. Source files

| Part | Files |
|---|---|
| Backend | `xbmc/platform/win32/WebBackendWin32.h`, `WebBackendWin32.cpp` |
| Kodi side of the backend, `CreateWebBackend()` | `xbmc/platform/win32/WebBackendWin32Host.cpp` |
| Page layers, DirectComposition tree | `xbmc/windowing/windows/PageLayerWin32.h`, `PageLayerWin32.cpp` |
| Top layer | `xbmc/rendering/dx/TopLayerDX.h`, `TopLayerDX.cpp` |
| Window system hooks | `xbmc/windowing/windows/WinSystemWin32DX.h`, `WinSystemWin32DX.cpp` |
| SDK | `cmake/modules/FindWebView2.cmake`, `tools/depends/target/webview2/WEBVIEW2-VERSION` |
| HbbTV polyfill | `cmake/scripts/common/HbbTVPolyfill.cmake`, `tools/depends/target/orb-polyfill` |

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

## 2. Build
The backend is built for Windows desktop only. UWP builds (`CMAKE_SYSTEM_NAME=WindowsStore`) have no web view backend.

The WebView2 SDK is an optional dependency. The `ENABLE_WEBVIEW2` switch takes Kodi's usual values:
- `AUTO`, the default, uses an SDK that is already in the dependencies:
  - `project\BuildDependencies\<arch>\include\WebView2.h`;
  - `project\BuildDependencies\<arch>\bin\WebView2Loader.dll`.

  `download-dependencies.bat` does not put an SDK there, so a fresh checkout builds without web views.
- `ON` fetches the SDK's NuGet package and unpacks its headers and loader into the dependencies when CMake configures. The version and SHA-512 come from `tools/depends/target/webview2/WEBVIEW2-VERSION` (1.0.4402.50). Configure stops if the package cannot be fetched.
- `OFF` leaves the SDK out.

Configure a 64bit build with web views:
```
cmake -G "Visual Studio 17 2022" -A x64 -DENABLE_WEBVIEW2=ON %userprofile%\kodi
```

The configure summary says `WEBVIEW2 enabled: Yes` or `WEBVIEW2 enabled: No`. Where `AUTO` finds no SDK, CMake also prints `Could NOT find WebView2`, with the reason "the dependencies hold no WebView2 SDK, -DENABLE_WEBVIEW2=ON fetches 1.0.4402.50".

With the SDK:
- `HAS_WEB_BACKEND` is defined, and the backend, the page layers, the top layer, the web player and the web OSD are compiled.
- `dcomp.lib` is linked through a `#pragma comment(lib)` in `PageLayerWin32.cpp`.
- `WebView2Loader.dll` is copied beside `kodi.exe` with the other dependency DLLs.
- The HbbTV polyfill is downloaded and assembled by CMake into `system\hbbtv` beside `kodi.exe`.
  - It is ORB at the commit pinned in `tools/depends/target/orb-polyfill/ORB-POLYFILL-VERSION`, with Kodi's patches.
  - `002-observe-the-document.patch` is needed for WebView2, which runs document-created scripts before the document has an element.

Without the SDK, no Windows web view source is compiled and the window system is unchanged. The shared web view, web app and HbbTV sources are compiled anyway and stay inert without a backend.

> [!NOTE]
> An SDK already in the dependencies is used whatever its version. After a change of `WEBVIEW2-VERSION`, remove `WebView2.h` and `WebView2Loader.dll` from the dependencies, so that `ON` fetches the new SDK.

> [!WARNING]
> A patch added to `tools/depends/target/orb-polyfill` breaks an existing Visual Studio build directory: MSBuild runs only the patch step again, on the already patched source. A fresh build directory works, and so does removing `build\hbbtv-polyfill` in the build directory.

`BuildSetup.bat` copies the DLLs and the `system` folder of the build into the installer. Reading the script, `WebView2Loader.dll` and `system\hbbtv` would be packaged with it; this has not been run.

**[back to top](#table-of-contents)**

## 3. Runtime requirements
- **The Evergreen WebView2 runtime, installed on the machine.** Windows 11 includes it (**[Microsoft's distribution notes](https://learn.microsoft.com/microsoft-edge/webview2/concepts/distribution)**). Kodi neither ships a runtime nor names one: it uses the installed runtime.
- **`WebView2Loader.dll` beside `kodi.exe`.**

At start, Kodi asks the loader for the version of the installed runtime (`GetAvailableCoreWebView2BrowserVersionString`). If there is no loader or no runtime, Kodi creates no backend, logs `CWebBackendWin32: no WebView2 runtime installed, no web views`, and runs as a build without the SDK:
- there is no "Web apps" item on Home, as `System.SupportsWebApps` is false;
- there are no HbbTV settings;
- a web app asked to run logs that web apps are not available.

The loader honors `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER`. Set to an empty folder, it makes Kodi behave as on a machine without a runtime. That is how the case was tested, as Windows 11 does not let its runtime be removed.

If WebView2 does not start, the backend stays failed until Kodi restarts or loads another profile. [Section 6](#6-known-limitations-and-open-problems) says how views and storage clears are answered then.

The engine keeps the runtime version it started with: the backend does not act on WebView2's `NewBrowserVersionAvailable`. A runtime update therefore takes effect only once the engine has been stopped, or Kodi restarted.

**[back to top](#table-of-contents)**

## 4. Using it
**Web apps.** Kodi ships no web app. With a backend, Estuary's Home has a "Web apps" item that lists the web apps; Estuary's skin settings can hide it. A web app plays as a page in the web player, full screen. The web OSD offers navigation above the page.

**HbbTV.** HbbTV needs a PVR add-on that delivers a channel's Application Information Table. It can do so as a stream of type `PVR_CODEC_TYPE_AIT`, or as the URL of an XML AIT in the stream property `PVR_STREAM_PROPERTY_AITURL` (`aiturl`). The settings are in **Settings > PVR & Live TV > Playback > HbbTV**:

| Setting | Default | On Windows |
|---|---|---|
| Enable HbbTV applications | off | shown |
| Start HbbTV applications automatically | off | shown |
| Content filter lists | `easyprivacy` | shown |
| Allow DRM-protected video | on | shown, as the backend names key systems |
| Allow software decoding | off | hidden, the backend offers no choice |
| Clear HbbTV application data | action | shown from the Advanced settings level |

The **[HbbTV design](../design/hbbtv/README.md)** describes how an application starts (the red key, the OSD button, `PVR.HbbTVLaunch()`) and how keys are shared between the application and Kodi.

**HbbTV web apps.** A web app whose manifest has an `<hbbtv/>` element runs its page as an HbbTV application. It uses the same bridge and polyfill, without a channel.

**[back to top](#table-of-contents)**

## 5. What was verified
None of this has run on real hardware. Every run was in a QEMU virtual machine with this setup:

| Item | Setup |
|---|---|
| Operating system | Windows 11 Pro 26H2, OS build 26300.10251 |
| Graphics | Kodi on the Microsoft Basic Render Driver, so no GPU |
| Display | QXL display at 2560x1440 and 100% scale, on the Red Hat QXL controller's display-only WDDM driver |
| Virtual CPUs | Kodi: 2 or 12. PlayReady counts: 2, 4, 8 and 12. The test program's other runs: not recorded |
| Build | Kodi: Visual Studio 2022 17.14 (MSVC 19.44), Windows SDK 10.0.26100, x64 Release. The test program: MinGW-w64, cross-built on Linux |
| WebView2 | SDK 1.0.4402.50; Evergreen runtime 159.0.4402.72 and 159.0.4402.78 |

The test program runs the backend's code outside Kodi, with a window and a swap chain of its own. It called most methods of the backend; `SetViewVideoLayer()`, `SetCdmDirectory()`, `SetViewPageRect()` and `KeepTextFieldAbove()` were not driven. The cookie and owned-scheme findings of [section 6](#6-known-limitations-and-open-problems) come from it, as do the PlayReady results below.

Which code the tables ran on:
- **"In exclusive full screen".** An earlier revision of the Windows code, with the shared code of a slightly earlier revision.
- **"With earlier shared code".** An earlier revision of the Windows code, in which `PrepareEngine()` and `AwaitEngine()` took no cancel event, with an earlier revision of the shared web view, web player and HbbTV code.
- **"On earlier revisions" and the PlayReady results.** Earlier revisions of both, not repeated.

The code as it is here was built (12 virtual CPUs, `ENABLE_WEBVIEW2=ON`) and run with runtime .78, with three test web apps; the tables were not repeated on it:
- **An HbbTV application whose page holds frames of its own origin and of another.** The polyfill ran in the main document only, and the application reached Kodi through it. A request from the frame of the other origin got an empty answer, while the same request from the main document and from the frame of its own origin reached Kodi. Text field reports and the media state of a video came from frames of both origins.
- **An HbbTV application with a broadband video.** The video played in the polyfill's player page of the owned scheme, whose requests reached Kodi.
- **A plain web app whose frame of another origin posts Kodi's exit message with `chrome.webview.postMessage()`.** The message did not reach Kodi, and the web app kept running.

**In exclusive full screen, against a fullscreen window** (12 virtual CPUs, runtime .78, `ENABLE_WEBVIEW2=ON`):
- **How the runs were made.** In most runs "Enable debug logging" was on, so that Kodi draws its debug overlay and presents every frame. Kodi stays in exclusive full screen when a page starts showing, which is how the exclusive column was reached.
- **PresentMon.** PresentMon 2.6.1 records no presents in this virtual machine. The present path comes from Microsoft-Windows-DxgKrnl and Microsoft-Windows-DXGI events instead.
- **Temporary logging.** Two runs, one in each mode, logged every change in the result of Kodi's presents and of the top layer's, and in `GetFullscreenState()` of the swap chain presented.

| Check | Fullscreen window | Exclusive full screen ("Use fullscreen window" off) |
|---|---|---|
| Full-screen state | fullscreen window | In the run with temporary logging, `GetFullscreenState()` reported full-screen state for Kodi's swap chain at each of its presents, before, while and after a page showed. In another run, a toggle while the page showed logged it too. At start, Kodi's first `SetFullscreenState(TRUE)` failed in four starts of five; in the two of those checked later, its second call had set it |
| Present results, in the runs with temporary logging | `S_OK` | `S_OK` for every present of Kodi's swap chain and of the top layer, before and after the page layer; no `DXGI_STATUS_OCCLUDED` |
| Present path at Home | Kodi's presents are composed by DWM (present history `D3DKMT_PM_REDIRECTED_FLIP`). DWM's output goes through DxgKrnl's blt queue to the QXL display-only driver, with no flips | the same: the virtual machine composes in both modes |
| Web app | the page shows | the page does not show. Nothing new reaches the screen while the page layer exists, neither the tree nor Kodi's own swap chain. The screen shows a few frames of Kodi's Home from about when the page layer was made, alternating; in three runs of five some shots were black. Kodi, DWM and the page keep running |
| GUI above the page | the web OSD and the debug overlay show above the page | neither shows |
| Widevine web app | the video plays and shows | the video plays for 10 s, the test page's limit, unseen |
| Leaving exclusive full screen while the page shows | not applicable | after a toggle to a window, the page shows in the window |
| Back at Home | Kodi's GUI | Kodi's GUI shows again |

**With earlier shared code** (12 virtual CPUs, runtime .78, `ENABLE_WEBVIEW2=ON`, with temporary logging in the page layers), in this order:

| Check | Result |
|---|---|
| Build and start | Kodi starts with the backend. The first view starts the engine, which logs `CWebBackendWin32: WebView2 runtime 159.0.4402.78, URL schemes of Kodi: 1` |
| Home before any view | no DirectComposition tree, no commit; "Web apps" shown |
| First web app | the tree is made and committed once; the page shows |
| Page idle | no commit |
| Web OSD opened, then idle | the OSD shows above the page; no commit |
| Display adapter disabled and enabled with a page shown | device lost; the page layer is made anew on the new device and committed with the page. Kodi's window ends at 0x0, see [section 6](#6-known-limitations-and-open-problems) |
| Back at Home, from the logging only, as the window was off screen | the tree is dropped; no commit afterwards |
| A web app opened again, from the logging only | the tree is made again |
| No runtime (loader override), Kodi started anew | the log line of [section 3](#3-runtime-requirements); no tree; `System.SupportsWebApps` false; no "Web apps" item; HbbTV settings hidden; a web app refuses to run |

**On earlier revisions, not repeated:**

| Check | Result |
|---|---|
| `AUTO` without the SDK | configure reports `WEBVIEW2 enabled: No`, and otherwise the same dependencies and features as without these changes. No Windows web view, web player or web OSD object is compiled, and no object of the unchanged tree is dropped. Kodi starts without web apps |
| `OFF` | the same object list as `AUTO` without the SDK; Kodi not run |
| `ON` without the SDK in the dependencies | the SDK is fetched, `WEBVIEW2 enabled: Yes`, `WebView2Loader.dll` beside `kodi.exe` |
| Web app above Kodi, web OSD above the page | shown |
| Remote keys through JSON-RPC `Input.*` | keydown and keyup in the page |
| Keyboard keys (Left, A) | keydown and keyup in the page |
| Pointer | a trusted click at the button's position |
| Navigation | a link and a reload load new documents. Back and Forward were not run in Kodi; in the test program each loaded a new document |
| Content filter | the matching load is blocked (403), another one loads (200) |
| Storage profiles | one web app sees nothing of another's storage; storage is kept across a Kodi restart |
| Storage clear pending at start | the engine starts for the clear, and the storage is cleared |
| Display scale 150% | after the scale change, an HbbTV page is fitted to its 1280x720 layout again, also after a reload |
| Windowed at 720x480 | the page is laid out at 720x480 |
| Exit with a web app open | Kodi exits cleanly |
| Lost device with a page shown, by an adapter cycle and by removing the display driver | the page shows again in a new page layer; after the driver removal it shows at 1024x768 with the web OSD above it |
| HbbTV application, as an `<hbbtv/>` web app | the OIPF objects exist and the key set is taken. Enter and Left reach the page through the key policy as keydown and keyup; red arrives as key code 403 |
| Widevine `SW_SECURE_DECODE` | license in 0.78 s; the stream played for 10 s |
| ClearKey | granted; playback not run |
| PlayReady in Kodi (2 virtual CPUs) | refused in both attempts |
| `TestWebViewManager.*` | 50 tests passed |

**PlayReady, in the test program.** With a test license that allows unknown outputs, an SL2000 stream was decrypted, decoded and played to its end, but its video area stayed black on the virtual display, which offers no output protection. Without that allowance, Media Foundation stopped with `0xC0262500`.

WebView2 refused `com.microsoft.playready.recommendation` in a share of runs that grew with the guest's CPU count. Every refusal came within about 30 ms of the request.

| Virtual CPUs | Runs | Granted |
|---|---|---|
| 2 | 8 | 6 (one refused; in one, the key became usable but playback never started) |
| 4 | 8 | 5 |
| 8 | 8 | 0 |
| 12 | 8 | 0 |

Also observed in that program:
- WebView2 refuses while the app's window is not the foreground window;
- after one document asked for PlayReady, every later document of the same browser process was refused, also one of another storage profile;
- after a document played clear video, the next document was refused;
- a fresh browser process grants again, also after `StopEngine()`.

**Not verified:**
- the checks "with earlier shared code" and "on earlier revisions", on this tree;
- the changes to the shared code that came after the runs;
- any real hardware, and so any GPU:
  - presentation mode, multiplane overlays and frame pacing, with and without a page;
  - exclusive full screen with a page, where a GPU's driver can flip Kodi's swap chain without composition (**[Microsoft on flip model presentation](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model)**);
  - HDR with the tree above the video;
  - PlayReady's picture on a display with output protection, and SL3000;
- Windows 10, ARM64 and 32bit builds, Visual Studio 2026, and the installer;
- HbbTV from a live channel. The virtual machine had no PVR add-on, so channel switches by an application, the remote keys dialog and parental lock prompts were not run either;
- Kodi's keyboard for a page's text field;
- touch, pen and IME;
- more than one display;
- Back and Forward navigation in Kodi.

**[back to top](#table-of-contents)**

## 6. Known limitations and open problems
**Observed in runs:**
- **PlayReady is not reliable.**
  - In the runs, the share of refusals grew with the guest's CPU count; the cause is not established (see [section 5](#5-what-was-verified)).
  - A document is refused PlayReady after another document of the same browser process asked for it or played clear video. With one browser process for all views, this applies across views.
- **Exclusive full screen hides the page.** With "Use fullscreen window" off, Kodi stays in exclusive full screen when a page starts showing.
  - In the virtual machine nothing new then reaches the screen: neither the page, nor Kodi's GUI above it (the web OSD and the debug overlay), nor Kodi's own swap chain.
  - The screen shows a few frames of Kodi's Home from about when the page layer was made, alternating, and some shots were black. Kodi, DWM and the page keep running.
  - In the run with temporary logging, every present of Kodi's swap chain and of the top layer succeeded, with no `DXGI_STATUS_OCCLUDED`. Kodi's Windows code does not handle that status anyway. DXGI kept Kodi's swap chain in full-screen state.
  - When the page layer is made, DXGI logs the creation of the top layer's composition swap chain and the binding of its buffers to DWM (`BindBackBuffersToDwm`, `DWMRedirection`). Kodi's own swap chain logs no change. A fullscreen window logs the same.
  - Beyond that, the cause is not established. Since that machine composes even in exclusive full screen, a GPU's behavior is still to be seen.
  - By reading the code:
    - a later full-screen call of Kodi's `CWinSystemWin32::SetFullScreen()`, as for a display mode change, moves Kodi to a fullscreen window while a page shows, and a toggle moves it to a window;
    - regaining the focus while exclusive (`CWinSystemWin32::NotifyAppFocusChange()`) sets exclusive full screen again, page or no page.
- **Display changes.** After a display adapter is disabled and enabled while a web app is shown, Kodi's window ends at 0,0,0,0 while it stays the foreground window. With a page shown, Kodi runs no `CWinSystemWin32::SetFullScreen()` for the display changes. With no view it does, and its window keeps its size. The cause is not established.
- **Cookies of a supplied document are not kept.** A document an owner supplies sees its cookies, but the profile's cookie store does not keep them: they go in only as `Set-Cookie` headers of the custom response. Keeping them would need `ICoreWebView2CookieManager::AddOrUpdateCookie` and a `Set-Cookie` parser.
- **A storage clear misses owned schemes.** `ClearStorage()` (`ClearBrowsingDataAll`) leaves the storage of owned-scheme origins.
- **Seen in one run, not analyzed:**
  - a click on the web OSD's Back button did not activate it, and `Input.Left` did not move the OSD's focus;
  - Kodi's Home was drawn shifted to the left after the display scale went to 150% and back.

**Found by reading the code, not run:**
- **Browser process exit.** After the browser process ends on its own, the backend keeps its environment, creates later views on it and starts no new engine. A view whose renderer process ended is reported unavailable, but the backend keeps it.
- **Failed start.**
  - When the environment fails to start, the views waiting for it are reported unavailable with "WebView2 did not start".
  - When the backend's own check fails first (the loader lacks its function, or the runtime has gone since Kodi started), the views and clears waiting for the engine are never answered.
  - Storage clears asked for later are logged and never answered, so views of those profiles keep waiting.
- **Stopped while starting.** An engine stopped while it starts comes up anyway: the environment's completion still sets it ready after `StopEngine()` returned. The stop does not wake those waiting for the engine either.
- **Cancel ignored.** `PrepareEngine()` and `AwaitEngine()` wait until the engine is ready or has failed, without watching the cancel event.
- **Possible deadlock.**
  - A page request can open a modal dialog in Kodi, such as a parental lock prompt on a channel switch an HbbTV application asks for.
  - The backend's observer thread then waits for the dialog. Meanwhile it holds the lock that each keyboard key takes on its way to the key router while a view is shown.
  - The next keyboard key blocks Kodi's main thread on that lock, and the dialog gets no key.
- **Invisible GUI.** From the moment a page layer is made until WebView2 has filled its container, and for as long as filling it fails, Kodi's GUI above the page goes into a top layer that is not in the tree, and does not show.
- **HDR.** With HDR output, Kodi's GUI shader encodes for PQ. The top layer is an 8-bit BGRA swap chain with no HDR color space, so the GUI above a page would show wrong colors.
- **Late schemes.** A view that names a new owned scheme while the engine is starting gets an engine without it.
- **Content filters.** Only blocking rules apply. Element hiding (`css-display-none`) is not applied.
- **Key events.**
  - A keyboard key that types nothing, Enter included, is sent as `rawKeyDown` without text, so the page gets no `keypress` for it.
  - `KeyboardEvent.code` is empty for keyboard keys.
- **Mouse.**
  - Mouse events carry no button state, so a drag in the page is a move without a button.
  - A release is dropped while the page has no pointer area, so a press can stay down in the page.
- **Document addresses in the debug log.** With debug logging on, the URL of a document an HbbTV application navigates to appears in `kodi.log`, in the line Kodi's network code logs for every request it makes.
- **Script dialogs.** `alert()`, `confirm()` and `prompt()` calls other than Kodi's page requests are accepted at once, without being shown.
- **New windows.** A request for a new window navigates the view to its URL, from any frame and without a check of the URL.
- **No handlers.** The backend handles no permission requests, downloads, external protocols or client certificate requests, so WebView2's defaults apply to them.
- **Key systems.** The fixed list of key systems is reported for every document, also on a machine where one of them is not available.
- **The GUI above a page** is drawn in 8 bits per channel, also where Kodi's own swap chain has 10: the top layer needs the alpha channel, which a 10-bit swap chain has only 2 bits of.
- **Page audio** is out of reach of Kodi's volume and mute.
- **Touch, pen and IME** do not reach the page.
- **UWP and Xbox** have no backend. `IWebBackendWin32Host` gives the backend an `HWND`, and `IDCompositionDevice::CreateTargetForHwnd` is for desktop apps. A CoreWindow port needs another host and page layers on Windows.UI.Composition.

**[back to top](#table-of-contents)**

## 7. Next steps
1. **Repeat the checks "with earlier shared code" and "on earlier revisions" ([section 5](#5-what-was-verified)) on this tree**, then on real hardware.
2. **Compare presentation with PresentMon.**
   - Needs:
     - Windows 11 on a physical GPU whose driver supports independent flip and multiplane overlays, with the display at its native refresh rate, ideally HDR;
     - administrator rights for ETW;
     - PresentMon 2.x on `kodi.exe`, recording `PresentMode`, `MsBetweenPresents`, `MsBetweenDisplayChange`, `MsUntilDisplayed`, `AllowsTearing` and the color space. In the virtual machine it records nothing ([section 5](#5-what-was-verified)).
   - Four runs, each at Home idle and during video playback, with HDR off and, where the display allows, on:
     - (a) Kodi without these changes;
     - (b) with web views, before any view has shown;
     - (c) while a web view shows;
     - (d) after the view has closed.
   - Pass: (b) and (d) match (a) in presentation mode and timing. (c) is expected to be composed ("Composed: Flip"), as the GUI's alpha layer lies above the page; record it.
3. **Exclusive full screen with a page.**
   - **Goal.** The page and the web OSD are to show in exclusive full screen too. The proposal is that whether Kodi uses exclusive full screen would be decided once, when the engine starts, and kept while it runs. WebView2 has no off-screen rendering (**[WebView2Feedback #547](https://github.com/MicrosoftEdge/WebView2Feedback/issues/547)**).
   - **Shape 1: keep the DirectComposition tree** in exclusive full screen too.
     - **In the virtual machine it fails** ([section 6](#6-known-limitations-and-open-problems)). While the page layer exists over Kodi's exclusive swap chain, nothing new reaches the screen: neither the page, nor the GUI above it, nor Kodi's own swap chain. The machine composes even in exclusive full screen, so the result does not show what a GPU's exclusive mode does. It does not support shape 1 either.
     - **The cause is open.** A next step would be DWM's own events (Microsoft-Windows-DWM-Core), and a minimal Direct3D 11 program with the same window setup. Such a program would have a full-screen swap chain on its window and a topmost DirectComposition target whose tree holds a composition swap chain, and would separate Kodi from the platform.
     - **Still open on real GPUs**, with the code as it is: set "Use fullscreen window" off, and keep "Adjust display refresh rate" off for a test over live TV.
       - Open a web app, then the web OSD, and play a Widevine video.
       - Record PresentMon's present mode.
       - Kodi's debug info says `fullscreen exclusive` from the swap chain's state at its last resize. Under fullscreen optimizations Windows may still run it as a borderless window, and only PresentMon tells the two apart.
       - Repeat with fullscreen optimizations both on and off for `kodi.exe`.
     - **A closer virtual machine** would need a display driver that flips, such as one of a passed-through GPU. vgpu3d (**[fastchain/vgpu3d](https://github.com/fastchain/vgpu3d)**), a 3D virtio-gpu driver for Windows guests, describes its display path as DWM's output copied to the host, as in this machine.
   - **Shape 2, if shape 1 fails on GPUs too, for exclusive full screen only:**
     - root the views in an off-screen Windows.UI.Composition visual;
     - capture it with Windows.Graphics.Capture (`GraphicsCaptureItem.CreateFromVisual`);
     - hand the frames over as `PageBufferKind::D3D11_SHARED` buffers;
     - draw them between the video and the GUI, as the composed path does on Linux. That needs `CPageComposition`, today built on Linux and FreeBSD only, and a Direct3D 11 `IPageDrawer` still to be written.

     Expected limits:
     - protected video is expected to come out black. Every swap chain Chromium allocates for protected video carries `DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY` (**[swap_chain_presenter.cc](https://chromium.googlesource.com/chromium/src/+/main/ui/gl/swap_chain_presenter.cc)**), which keeps it from desktop duplication and remote access. Whether Windows.Graphics.Capture of a visual honors it is not established.
     - at least one frame of added latency (expected, not measured).
     - `CreateFromVisual` needs Windows 10 1809 or later.

     Not established:
     - whether a transparent page keeps its alpha in the capture, which HbbTV needs;
     - whether Windows draws its capture border into the frames of a visual that is not on screen.
4. **PlayReady.**
   - Find what decides the refusals.
   - Decide a process model. A view that needs PlayReady has to be the first PlayReady or video user of its browser process. It could get a browser process of its own, through a user data folder of its own, or the engine could be stopped before it.
   - Check SL2000's picture and SL3000 on a GPU with output protection.
5. **Recovery.**
   - After an unexpected browser process exit: drop the environment and start a new engine.
   - After a renderer process exit: drop the view.
   - An engine stopped while it starts: drop its environment when it arrives, and wake the waiters.
6. **Storage.**
   - Keep the cookies of supplied documents (`AddOrUpdateCookie`).
   - Clear the storage of owned-scheme origins, for example through the DevTools protocol's `Storage.clearDataForOrigin`.
7. **Element hiding.** Apply `CContentFilterViews::HiddenStyle()` to each document, as the Android backend does.
8. **Input.**
   - Touch and pen, through `SendPointerInput()`.
   - IME.
   - A `keypress` for Enter from a keyboard.
   - `KeyboardEvent.code`.
   - Button state on mouse moves.
9. **HDR** for the GUI above a page: an SDR GUI in the top layer, or a top layer with an HDR color space.
10. **The 0x0 window** after display changes with a page shown.
11. **Build.**
    - Let `download-dependencies.bat` provide the SDK, so that `AUTO` finds it.
    - Fetch the SDK again when `WEBVIEW2-VERSION` changes.
    - Build ARM64 and 32bit.
    - Build the installer with the backend.
12. **UWP and Xbox**, as outlined in [section 6](#6-known-limitations-and-open-problems).

**[back to top](#table-of-contents)**
