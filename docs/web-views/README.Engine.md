![Kodi Logo](../resources/banner_slim.png)

# The engine contract of web views
This document describes the contract every browser engine meets to show Kodi's web views: what an engine implements, and what Kodi gives it in return. It is written for Kodi developers and for anyone who brings another engine to Kodi. The web view layer is described in the **[web view design](../design/web-views/README.md)**; each platform's notes describe its backend: **[Linux](README.Linux.md)**, **[Windows](README.Windows.md)**, **[macOS](README.macOS.md)** and **[Android](README.Android.md)**.

## Table of Contents
1. **[What it is](#1-what-it-is)**
2. **[The program](#2-the-program)**
3. **[The channel](#3-the-channel)**  
  3.1. **[Frames and envelope](#31-frames-and-envelope)**  
  3.2. **[Messages](#32-messages)**  
  3.3. **[A view's setup](#33-a-views-setup)**
4. **[The transport on Linux](#4-the-transport-on-linux)**
5. **[The sockets](#5-the-sockets)**
6. **[What an engine program implements](#6-what-an-engine-program-implements)**
7. **[Platform web views](#7-platform-web-views)**
8. **[Source files](#8-source-files)**
9. **[Limits of the contract today](#9-limits-of-the-contract-today)**

## 1. What it is
The contract has one form for every engine: `IWebBackend` (`xbmc/web/IWebBackend.h`), which Kodi's web view manager calls, and `IWebBackendObserver`, through which a backend reports to Kodi. An engine comes as an add-on of the type `kodi.webengine`, which the setting "Web engine" (`web.engine`) chooses.

- **A platform's web view** meets the contract inside Kodi's process: its backend calls the platform's API, and the platform's view is Kodi's built-in engine add-on there. WebView2 on Windows, WKWebView on macOS and Android WebView do so ([section 7](#7-platform-web-views)).
- **An engine program** meets the contract outside Kodi's process. The backend of an engine program (`CWebBackendProcess`, `xbmc/web`) is the same on every platform: it starts the program of the chosen engine add-on, turns each call into a message on the *channel*, and restarts the program when it ends. Beneath it, a *transport* (`IWebEngineTransport`) carries the pages' pictures and Kodi's input and holds what belongs to the platform; on Linux it is a Wayland compositor inside Kodi, and the audio and video of pages go through two *sockets*.

Kodi holds what every engine uses alike: views and their setup, requests from a page, content rules and their matching, the DOM key each remote key stands for, and the sockets. The engine holds what belongs to it: how it applies a view's setup, the product token Kodi puts in user agents, and how it turns input into a page's events.

**[back to top](#table-of-contents)**

## 2. The program
- **Add-on.** The engine add-on's `addon.xml` names the engine's program as its entry point for each platform it serves (`library_linux`, `library_windx`, `library_osx`), as Kodi's convention for entry points allows; Kodi finds it as a binary add-on's library (`CWebEngine::ExecutablePath()`) and starts it as a program. The add-on imports `kodi.webengine.bridge` at the version of the channel it speaks. A program runs where a transport exists and the window system has a page layer for its buffers, which today is Linux on GBM and Wayland with OpenGL ES.
- **Start.** Kodi starts the program without arguments with the first view or the first clear of a storage profile, or earlier where a feature asks for it (`PrepareEngine()`) and the setting "Start the web client ahead of use" is on. All views share one program.
- **Environment.** The program inherits Kodi's environment and gets:
  - the channel's connection on the descriptor named by `KODI_WEB_CHANNEL`;
  - the four directories it keeps its files in: data, configuration and state in the Kodi profile, and the cache in Kodi's temporary directory, each per Kodi profile;
  - the path of the audio socket (`KODI_WEB_AUDIO_SOCKET`), of the video socket where Kodi shows page video on a plane (`KODI_WEB_VIDEO_SOCKET`), and the Widevine CDM's directory once one is installed (`KODI_WEB_CDM_DIR`).

  On Linux it finds its Wayland connection on the descriptor named by `WAYLAND_SOCKET`, without `WAYLAND_DISPLAY`, and the four directories as `XDG_DATA_HOME`, `XDG_CONFIG_HOME`, `XDG_STATE_HOME` and `XDG_CACHE_HOME`. On POSIX the descriptors are those after the standard streams, in that order (`CWebEngineProgramPosix`).
- **Stop.** Kodi stops the program with `SIGTERM` and kills it once the exit timeout passes; it closes its end of the channel after it has reaped the program. The program exits with status 0 when it is stopped and with a failure status when it cannot start or loses Kodi; Kodi logs the status and acts the same for every value. When the program exits, its views close and the next request starts it again, unless the transport itself stopped; views are then unavailable until Kodi starts the backend again.

**[back to top](#table-of-contents)**

## 3. The channel
### 3.1. Frames and envelope
- **Connection.** One connection of its own per program, the same on every platform; on Linux an `AF_UNIX` stream socket pair (`CWebEngineChannelPosix`).
- **Frames.** One frame per message, of unsigned 32-bit little-endian integers and bytes: the envelope's length, the number of bodies, each body's length, the envelope, then the bodies (`CWebChannelStream`). A receiver grows its buffer as bytes arrive, never ahead of them, up to a maximum frame size; Kodi's is that of the largest `channel.document` request within its bounds, 1279353 bytes (`MAX_ENGINE_FRAME_BYTES`, `CWebChannelStream`). A frame past the maximum, which Kodi refuses as its header arrives, a frame that cannot be held, an envelope that is not valid, a body index out of range, or a connection that ends inside a frame ends the connection.
- **Envelope.** JSON with the channel version (`v`), the kind (`k`: an event `ev`, a request `req` or its reply `rep`), a request's number (`id`), the operation (`op`) and its members (`b`), where a member that carries bytes names a body by its index (`CWebChannel`). An envelope nests two levels at most (`MAX_CHANNEL_ENVELOPE_DEPTH`), its members being one object of scalars. A message of another channel version ends the connection. Kodi ignores an engine event it does not know; any other message it cannot take ends the engine.
- **Bounds.** An engine keeps every field within Kodi's bound for it, so that every message, an event Kodi does not take included, fits the frame maximum. A URL is at most 8000 bytes, the least RFC 9110 section 4.1 recommends supporting (`MAX_URL_BYTES`), and a title as long (`MAX_TITLE_BYTES`); a `channel.document` request's `mimeType` is at most 255 bytes (RFC 6838 section 4.2, `MAX_MIME_TYPE_BYTES`) and its `cookies` those of one domain, at most 50 of 4096 bytes each, the least RFC 6265 section 6.1 asks a user agent to keep (`MAX_COOKIE_HEADER_BYTES`); a page request is at most 48136 bytes, the largest report of a focused text field (`MAX_PAGE_REQUEST_BYTES`, all in `xbmc/web/WebInputLimits.h`). Past a bound, the engine does what Kodi would: it cuts a title on a character boundary, sends a URL as empty, answers a page request with an empty answer and a resource request with none, and loads a document itself.
- **Order.** The program reports its abilities (`engine.abilities`), then `engine.ready`; Kodi sends nothing before. On Linux a view counts as created once both its `view.created` and its Wayland binding (`create_view`) have arrived, in either order, and as closed with `view.closed`.

### 3.2. Messages
| Operation | Kind, from | Members |
|---|---|---|
| `engine.abilities` | ev, engine | `engine`, `product`, `encryptedMedia`, `cdmFromKodi`, `videoToKodi`, `audioToKodi`, `contentRules` |
| `engine.ready` | ev, engine | none |
| `view.open` | ev, Kodi | `view`, `setup` ([section 3.3](#33-a-views-setup)) |
| `view.created`, `view.closed`, `view.exit` | ev, engine | `view` |
| `view.unavailable` | ev, engine | `view`, `reason` |
| `view.video` | ev, engine | `view`, `videoId` |
| `view.show`, `view.hide`, `view.close` | ev, Kodi | `view` |
| `navigation.load` | ev, Kodi | `view`, `url` |
| `navigation.back`, `navigation.forward`, `navigation.reload` | ev, Kodi | `view` |
| `navigation.document`, `navigation.url` | ev, engine | `view`, `url` |
| `navigation.title` | ev, engine | `view`, `title` |
| `navigation.state` | ev, engine | `view`, `canGoBack`, `canGoForward` |
| `media.state` | ev, engine | `view`, `video`, `audio`, `paused` |
| `channel.script` | ev, Kodi | `view`, `script` (body) |
| `channel.page` | req, engine; rep, Kodi | `view`, `body` (body); reply `view`, `answer` (body) |
| `channel.document` | req, engine; rep, Kodi | `view`, `url`, `mimeType`, `cookies`; reply `view`, `document` (none to let the engine load it) |
| `channel.resource` | req, engine; rep, Kodi | `view`, `url`; reply `view`, `resource` (none for no such resource) |
| `profile.clear` | ev, Kodi | `profile` |
| `profile.cleared` | ev, engine | `profile` |
| `filter.list` | ev, Kodi | `name`, `rules` (body) |
| `filter.remove` | ev, Kodi | `name` |
| `filter.prepared` | ev, engine | `name`, `prepared` |
| `filter.progress` | ev, engine | `name`, `stage`, `done`, `total` |
| `input.key` | req, engine; rep, Kodi | reserved: `view`, `code`, `scancode`, `sym`, `mod`, `unicode`, `combination`, `text`, `down`, `repeat`; reply `view`, `target` |
| `input.held` | ev, engine | reserved: `view` |
| `filter.check` | req, engine; rep, Kodi | reserved: `view`, `url`, `topUrl`, `mainFrame`, `method`, `accept`, `range`, `ping`; reply `view`, `block`, `style` |

Kodi bounds what a page hands it through these messages where it keeps or uses the value: URLs, titles, a text field's text, page request bodies and cookies.

### 3.3. A view's setup
`view.open` carries `storageProfile`, `userAgent`, `loadHeaders`, `viewportWidth`, `viewportHeight`, `documentStartScripts` (each a body with `allFrames`), `contentFilters` (each a name and its rules as a body), `contentFilterLists`, `transparent`, `pageRequestPrompt`, `ownedSchemes`, `documentRequests`, `encryptedMedia` and `softwareVideoDecoding` (`WebViewSetup` in `xbmc/web/WebTypes.h`). An engine that ignores `encryptedMedia` still gives a view without encrypted media none, as Kodi's own script takes the API from its documents.

**[back to top](#table-of-contents)**

## 4. The transport on Linux
`CWebEngineTransportWayland` (`xbmc/web/wayland`) over `CWaylandHost` (`xbmc/platform/linux/waylandhost`), on a thread of its own.
- **Compositor.** `wl_compositor`, `wl_shm`, `wl_output`, `wl_seat` with the XKB keymap of Kodi's libinput keyboard layout on GBM and xkbcommon's default elsewhere, compiled when the backend starts, and without key repeat of its own, as Kodi sends its repeats as further presses; `xdg_wm_base` version 1, where a popup request is a protocol error that ends the client; `zwp_linux_dmabuf_v1` version 4 with ARGB8888 and ABGR8888 linear and, on GBM, a scanout tranche from when a page is shown on a display plane until one is shown on a layer that is not; `wp_presentation` and `zwp_text_input_manager_v3`. A surface given a `wl_shm` buffer counts as having none: Kodi releases the buffer at once and unmaps the surface.
- **Binding.** The protocol `kodi_bridge_v1` (`protocol/kodi-bridge-v1.xml`) binds each view to its surface: `kodi_bridge_manager_v1.create_view(id, view, surface)` and `kodi_bridge_view_v1.destroy`; a binding for a view Kodi did not open is the protocol error `invalid_view`. The client takes the protocol file as Kodi ships it.
- **Keys and text.** Kodi names the DOM key value each remote key stands for (`WebRemoteKeyDomKey()`) and sends keys through the seat as Linux input event codes (`WebRemoteKeyInputCode()`); the view's surface holds the keyboard and text-input focus only while its page takes the keys. Text comes through text-input-v3.
- **Build.** Kodi's build adds the transport where the Wayland server libraries and `memfd_create()` are found, for its GBM and Wayland platforms with OpenGL ES, and learns of the program's end through `pidfd_open()`.

Another platform adds a transport of its own beneath the same channel: Android can show another process's views in Kodi's window (`SurfaceControlViewHost`, API level 30). On macOS and Windows a program would hand over IOSurfaces or shared Direct3D textures. On iOS and iPadOS only entitled browser apps may run an engine in processes of its own. FreeBSD can take the Linux transport once its build provides the program start and memfds.

**[back to top](#table-of-contents)**

## 5. The sockets
- **Audio (`kodi-web-audio`, `xbmc/web/wayland/kodi-web-audio.h`).** A Unix socket, one connection per sink: the sink says HELLO, gives its stream's format (FORMAT) and sends PCM or IEC 61937 bursts (DATA), which Kodi plays through AudioEngine (`CWebAudioSink`); a page shared with the sink carries the playback state.
- **Video (`kodi-web-video`, version 2, `xbmc/web/wayland/kodi-web-video.h`).** A Unix socket on GBM, one connection per sink: the sink's HELLO names the view's video identifier, which the engine reports on the channel (`view.video`) and may change in a view's life; the sink then hands decoded frames as DMA-BUF objects for Kodi's video plane, one sink at a time, that of the view holding Kodi's video layer. A sink whose identifier no view has reported yet waits for that report; one without an identifier is closed. The video socket identifies a view; it does not authenticate the sink. The client takes the header as Kodi ships it.
- **Content rules.** Kodi converts Adblock Plus filter lists into content rules: JSON in WebKit's content blocker format, limited to what Kodi's own matcher decides. The actions are block, ignore-previous-rules and css-display-none; a trigger holds url-filter, url-filter-is-case-sensitive, resource-type, load-type and one of if-domain, unless-domain, if-top-url and unless-top-url. An engine that takes such rules applies them; for any other, Kodi decides each load.

**[back to top](#table-of-contents)**

## 6. What an engine program implements
It is installed as an add-on of the type `kodi.webengine`. It reads its two connections from `KODI_WEB_CHANNEL` and `WAYLAND_SOCKET`, reports its abilities (its name and product token, encrypted media, a CDM from Kodi, video and audio to Kodi, content rules), then `engine.ready`. It makes each view an `xdg_toplevel` surface bound with `create_view`, reports it created (`view.created`) with its video identifier (`view.video`), and draws it into linux-dmabuf buffers at the size Kodi configures. It applies each view's setup before the first load, with the content rules or by asking about each load. It turns a `window.prompt()` call with the setup's marker into a page request and returns the answer. It takes input from the seat, a repeated press as a repeat, gives the page the listed DOM key for each remote key, and takes text through text-input-v3. It keeps its files under the XDG base directories it is given and chooses its engine's Wayland platform itself. The sockets and the CDM are optional, each reported as an ability where the engine has it.

**[back to top](#table-of-contents)**

## 7. Platform web views
A platform's web view meets the same contract inside Kodi, with no program, channel or sockets; each row is a group of the contract's items and the platform API that carries it. Windows is described from Kodi's code; for macOS and Android the table names the platform's API.

| Group | `IWebBackend` and observer | Engine program | WebView2 | WKWebView | Android WebView |
|---|---|---|---|---|---|
| Engine life | `Start()`, `Stop()`, `PrepareEngine()`, `StopEngine()`, `OnEngineAbilities()`, `GetEngineProduct()` | program start; `engine.abilities`, then `engine.ready`; `SIGTERM` and the exit status | `CreateCoreWebView2EnvironmentWithOptions`, `add_BrowserProcessExited` | a `WKProcessPool` the views share | the first `WebView` |
| Views | `OpenView()`, `CloseView()`, `SetViewVisible()`, `SetViewPageRect()`; `OnViewCreated()`, `OnViewUnavailable()`, `OnViewClosed()`, `OnViewExit()` | `view.open`, `view.close`, `view.show`, `view.hide`; `view.created`, `view.unavailable`, `view.closed`, `view.exit`; `create_view` | composition controllers, `put_RootVisualTarget`, `add_WindowCloseRequested` | `WKWebView`, `WKWebViewConfiguration`, `WKUIDelegate webViewDidClose:` | `WebView`, `WebChromeClient.onCloseWindow()` |
| Navigation | `LoadUrl()`, `Navigate()`; `OnViewNewDocument()`, `OnViewUrl()`, `OnViewTitle()`, `OnViewHistory()` | `navigation.load`, `.back`, `.forward`, `.reload`; `navigation.document`, `.url`, `.title`, `.state` | `Navigate`, `GoBack`, `add_SourceChanged`, `add_DocumentTitleChanged`, `add_HistoryChanged` | `loadRequest:`, `goBack`, `WKNavigationDelegate`, key-value observing of `URL`, `title`, `canGoBack` | `loadUrl()`, `goBack()`, `WebViewClient`, `WebChromeClient.onReceivedTitle()` |
| Scripts and page requests | setup's scripts, `RunScript()`; `OnViewPageRequest()`, `OnViewDocumentRequest()`, `OnViewResourceRequest()` and their answers | setup members; `channel.script`; `channel.page`, `channel.document`, `channel.resource` | `AddScriptToExecuteOnDocumentCreated`, `ExecuteScript`, `add_ScriptDialogOpening`, `add_WebResourceRequested`, custom scheme registrations | `WKUserScript`, `evaluateJavaScript:`, the text input panel of `WKUIDelegate`, `decidePolicyForNavigationResponse:`, `WKURLSchemeHandler` | `WebViewCompat.addDocumentStartJavaScript()`, `evaluateJavascript()`, `WebChromeClient.onJsPrompt()`, `WebViewClient.shouldInterceptRequest()` |
| Input | `SendKey()`, `EnterText()`, `SetViewPointerArea()`, `SetViewTakesKeys()`; `OnViewKey()`, `OnViewKeyHeld()`, `OnViewInput()` | `wl_seat` keyboard, pointer and touch; `zwp_text_input_v3`; `input.key`, `input.held` reserved | `CallDevToolsProtocolMethod` with `Input.dispatchKeyEvent`, `SendMouseInput` | `NSEvent`, `keyDown:`, `keyUp:` | `KeyEvent`, `View.dispatchKeyEvent()` |
| Media | `OnViewMediaState()`, `SetViewVideoLayer()`, `SetCdmDirectory()`, `GetPlatformKeySystems()` | `media.state`; `kodi-web-audio`; `kodi-web-video` with `view.video`; `KODI_WEB_CDM_DIR` | `postMessage` to `add_WebMessageReceived` | `WKScriptMessageHandler` | `WebViewCompat.addWebMessageListener()` |
| Storage | the setup's storage profile, `ClearStorage()`; `OnStorageCleared()` | setup member; `profile.clear`, `profile.cleared` | profiles (`put_ProfileName`), `ClearBrowsingDataAll` | `WKWebsiteDataStore` by identifier (macOS 14), its removal | profiles of androidx.webkit (`MULTI_PROFILE`), `ProfileStore.deleteProfile()` |
| Content filters | the setup's filters, `SetContentFilterList()`; `OnContentFilterListPrepared()`, `OnContentFilterListCompiling()`, `OnViewContentCheck()` | setup member; `filter.list`, `filter.remove`; `filter.prepared`, `filter.progress`; `filter.check` reserved | Kodi's matcher on `add_WebResourceRequested` | `WKContentRuleListStore`, `addContentRuleList:` | Kodi's matcher on `shouldInterceptRequest()` |
| Pictures | `GetPageSource()` and the page layer | linux-dmabuf buffers on a Wayland surface, paced by frame callbacks | a DirectComposition visual | an `NSView` | an `android.view.View` |

Through the sockets and the CDM hand-over, only an engine program gives Kodi a page's audio and video and takes the Widevine CDM Kodi installed; a platform's web view plays them itself.

**[back to top](#table-of-contents)**

## 8. Source files
| Part | Files |
|---|---|
| The contract | `xbmc/web/IWebBackend.h`, `xbmc/web/WebTypes.h` |
| The backend of an engine program | `xbmc/web/WebBackendProcess.*`, `xbmc/web/IWebEngineTransport.h` |
| Program start | `xbmc/web/WebEngineProgram.*`, `xbmc/platform/posix/utils/WebEngineProgramPosix.*` |
| Channel | `xbmc/web/WebChannel.*`, `xbmc/web/WebChannelStream.*`, `xbmc/platform/posix/utils/WebEngineChannelPosix.*` |
| Linux transport | `xbmc/web/wayland/WebEngineTransportWayland.*`, `xbmc/platform/linux/waylandhost/` |
| Sockets | `xbmc/web/wayland/WebAudioServer.*`, `xbmc/web/WebAudioSink.*`, `xbmc/web/wayland/WebVideoServer.*`, `kodi-web-audio.h`, `kodi-web-video.h` |
| Engine add-on | `xbmc/addons/WebEngine.*`, `addons/kodi.webengine.bridge/addon.xml` |

**[back to top](#table-of-contents)**

## 9. Limits of the contract today
- No backend acts on the request to pause a page's media (`SetViewMediaPaused()`).
- A filter list's compile progress (`filter.progress`) comes from an engine program only.
- WebView2 applies a filter list's element hiding style to no document, and takes no touch input from Kodi.
- `input.key`, `input.held` and `filter.check` are defined and handled by Kodi; no engine program sends them yet.

**[back to top](#table-of-contents)**
