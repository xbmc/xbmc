![Kodi Logo](../resources/banner_slim.png)

# Web views on Linux
This document describes how Kodi shows web pages on Linux through WPE WebKit. It covers how the backend works, how pages, their video and their audio reach the screen and the speakers, how the display planes are arranged on GBM for every user, how to build and run it, what has been verified and on what, and what is still open. It is written for Kodi developers working on Linux and for anyone who takes this code further. The web view layer that all platforms share is described in the **[web view design](../design/web-views/README.md)**, and HbbTV in the **[HbbTV design](../design/hbbtv/README.md)**. The contract every engine meets is described in the **[engine contract](README.Engine.md)**.

## Table of Contents
1. **[What it is](#1-what-it-is)**  
  1.1. **[Engine and process model](#11-engine-and-process-model)**  
  1.2. **[How a page reaches the screen](#12-how-a-page-reaches-the-screen)**  
    1.2.1. **[Display planes on GBM](#121-display-planes-on-gbm)**  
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

Both open *web views* through `CWebViewManager` (`xbmc/web`), which hands them to the platform's backend behind `IWebBackend`. On Linux that backend is `CWebBackendWayland` (`xbmc/web/wayland`). It runs WPE WebKit in a process of its own, as a client of a Wayland host inside Kodi.

**[back to top](#table-of-contents)**

### 1.1. Engine and process model
- **The engine client.** Kodi does not link WPE WebKit. It starts a separate program, which embeds WPE WebKit and speaks Kodi's protocol. The program comes with a web engine add-on (type `kodi.webengine`, `CWebEngine` in `xbmc/addons/WebEngine.h`), a project of its own, built and installed separately from Kodi ([section 3](#3-runtime-requirements)).
- **The engine add-on.** The setting "Web engine" (`web.engine`) chooses the add-on. Where it names none and exactly one engine add-on is installed and enabled, Kodi takes that one (`SetDefaultWebEngine()`). Without an active engine add-on the web view manager starts no backend and logs `CWebViewManager: no web engine add-on is active`; enabling an engine add-on or choosing one starts it. Disabling the chosen add-on returns the setting to its default. An engine add-on imports `kodi.webengine.bridge` at the version of the bridge it speaks, so Kodi takes only an engine whose import it satisfies.
- **Spawning.** The program is the add-on's `library_linux` entry point, found as a binary add-on's library is (`CWebEngine::ExecutablePath()`), run with no arguments. Kodi passes a Wayland connection on the first inherited descriptor, named in `WAYLAND_SOCKET`, and a separate channel connection named in `KODI_WEB_CHANNEL`; `WAYLAND_DISPLAY` is removed. There is no Wayland socket in the file system.
- **Environment.** The program gets Kodi's environment (`CWaylandHost::ClientEnvironment()`) with:
  - the XDG base directories in the Kodi profile: `XDG_DATA_HOME` as `special://profile/webdata`, `XDG_CONFIG_HOME` as `special://profile/webconfig`, `XDG_STATE_HOME` as `special://profile/webstate`, and `XDG_CACHE_HOME` as a directory under `special://temp/webcache` named by a digest of the Kodi profile's path (`KodiProfileKeyDigest()`). Kodi creates them before it starts the program;
  - `KODI_WEB_CDM_DIR`, where Kodi knows a Widevine CDM ([section 1.4](#14-audio-video-and-drm));
  - the paths of Kodi's audio socket (`special://temp/webaudio.sock`) and, on GBM with OpenGL ES, of its video socket (`special://temp/webvideo.sock`).
- **The Wayland host.** `CWaylandHost` (`xbmc/platform/linux/waylandhost`) is a minimal compositor on a thread of its own. It offers `wl_compositor`, `wl_shm`, `wl_output`, `wl_seat`, `xdg_wm_base` (without popups, [section 6](#6-known-limitations-and-open-problems)), `zwp_linux_dmabuf_v1` version 4, `wp_presentation`, `zwp_text_input_manager_v3` and `kodi_bridge_manager_v1`.
- **The bridge protocol.** `kodi_bridge_v1` (`xbmc/platform/linux/waylandhost/protocol/kodi-bridge-v1.xml`) binds each view to the `wl_surface` it draws into and carries the messages of a channel in both directions. A message is a JSON envelope with zero or more bodies, each in a sealed memfd. The operations are those of `xbmc/web/WebChannel.h`. Kodi checks the channel version of each message; on a mismatch it logs `CWebChannel: the engine speaks version ... of the channel`. The protocol is marked experimental.
- **One engine for all views.** All views share one engine process; each view is one surface. A second thread of the backend hands the engine's messages to Kodi, so that Kodi may block in those calls while the host keeps serving the engine.
- **Start and stop.**
  - The first view or storage clear starts the engine. With "Start the web client ahead of use" on (the default) and HbbTV enabled, it starts earlier: when the PVR manager starts, and when a channel signals applications.
  - On stop, Kodi sends the engine `SIGTERM`, then `SIGKILL` after 25 s (`CLIENT_EXIT_TIMEOUT`).
  - When the engine exits or crashes, Kodi logs `the web engine (pid ...) ended with status ...` and ends every view: the views it had created are closed, those still waiting for it are reported unavailable. The next request starts a new engine.
  - Choosing another Widevine CDM ends the engine.
  - Choosing another engine add-on ends the running engine once no view and no storage clear is left; the next view starts the engine chosen.
- **What the engine can do.** The engine reports its abilities when it starts: its name and product token, encrypted media, a CDM from Kodi, video to Kodi, audio to Kodi, content rules. Kodi keeps the last report, with the id and version of the engine add-on it came from, in `special://profile/webengine.json`, so that settings depending on it show before the engine has started.
- **Pages.** The engine client adds its user scripts to every page. Owned URL schemes (`orb` for HbbTV applications) are registered with WebKit and marked secure. Kodi converts Adblock Plus filter lists into WebKit content blocker rules itself (`CContentFilterLists`) and sends them to the engine, which compiles them into its store.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.2. How a page reaches the screen
The engine draws each view into dma-buf buffers in ARGB8888 or ABGR8888, linear only, as a page lies above Kodi's video and carries alpha there; `wl_shm` buffers are given straight back and never shown. The buffers of the shown view go to a *page layer*, which the web view manager asks the window system for; the buffers of every other view go back at once. The page layer's frames tell the engine when to draw the next one.

| Window system | Page layer | The page | A page's video |
|---|---|---|---|
| GBM, OpenGL ES, atomic DRM | `CPageLayersGbm` | on the page plane, or composed | on the video plane, beneath the page, where the page plane exists and the PRIME render method is "Direct To Plane"; else drawn by the engine into the page |
| GBM, OpenGL ES, legacy DRM | `CPageLayersGbm` | composed | drawn by the engine into the page |
| Wayland, OpenGL ES | `CComposedPageLayers` | composed | drawn by the engine into the page |
| GBM or Wayland with OpenGL, X11 | none | no web views ([section 3](#3-runtime-requirements)) | |

- **Composed.** `CPageComposition` (`xbmc/windowing/linux/PageLayerComposed.cpp`) draws the page with OpenGL ES (`CPageDrawerGLES`) into Kodi's GUI framebuffer, as the window manager's media overlay: after the media window, so above the video, and before the dialogs, so below the OSD and the web OSD, and only while a media window is active.
- **Order.** From bottom to top: the video, the page, Kodi's GUI. An HbbTV application's page is transparent and lies above the broadcast video. A web app's page takes the place of the video.
- **Placement.** Pages are laid out in screen pixels, at the size of their place on the screen, whatever size Kodi's GUI renders at. A web app that names a viewport (`<viewport width="..." height="..."/>`) is laid out at that viewport, scaled evenly to cover its place but to no more pixels than the screen has (`PageSurfaceSize()`). HbbTV applications get the 1280x720 application plane as their viewport unless their web app names one.

#### 1.2.1. Display planes on GBM
On GBM the arrangement of the display planes is fixed when Kodi creates its window: at start, whenever the GUI's resolution changes, that is the mode's size capped by "Limit GUI size", and when the PRIME decoder or the PRIME render method setting changes. It follows those two settings and the display's planes and nothing else: it is the same whether a web view is ever opened or not, also in builds without the web view backend ([section 2](#2-build)).

- **The roles.** `CDRMUtils::FindGuiPlane()` gives each plane of the crtc a role from what it takes (`GetPlaneAbilities()`), and `ChoosePlaneRoles()` (`drm/DRMPlaneStack.cpp`) decides, taking the planes in the order the driver lists them. With the PRIME decoder disabled, or with a PRIME render method other than "Direct To Plane" (the default is "EGL"), the GUI plane is alone: the first plane that takes the GUI's framebuffer. With the PRIME decoder enabled and "Direct To Plane":
  1. The *video plane* is the plane with the most YUV formats, the first one on a tie.
  2. Above it, the first plane that takes the GUI's framebuffer (its size, format and modifier) and has a plane taking ARGB8888 linear that fits between the two is the *GUI plane*, and the first such plane between them is the *page plane*.
  3. Where no page plane fits under any GUI plane, the shape is the video plane under the GUI plane. Where no plane stacks above a video plane, the GUI plane is alone.

  On amdgpu the GUI plane is the primary plane. The planes are stacked by writing their `zpos` in the first commit after the choice. On a driver without `zpos`, two planes stack by plane id and three never do.
- **The shapes.**

  | Shape | Video | Pages | Page video |
  |---|---|---|---|
  | video, page, GUI | direct to plane on the video plane | on the page plane | on the video plane |
  | video, GUI | direct to plane on the video plane | composed | drawn by the engine |
  | GUI only | OpenGL ES | composed | drawn by the engine |

  The first two shapes exist only with the PRIME decoder enabled and the PRIME render method "Direct To Plane". With "EGL", the default, the shape is GUI only. Legacy DRM (no atomic modesetting) always gets the GUI plane alone, the first plane that takes the GUI.
- **The test.** One `TEST_ONLY` commit with the mode set lights the planes with a role together: the GUI plane with the GUI's own framebuffer, the page plane with an ARGB8888 and the video plane with an NV12 dumb buffer of the mode's size, every other plane of the crtc off. If the display refuses it, a second test leaves the video plane unlit. If that is refused too, no plane takes pages and the video and GUI planes are used untested. Kodi logs the outcome after the function's signature, here on the Allwinner H618:
  ```
  Using gui plane id:39, format:AR24, modifier:LINEAR, video plane id:33, page plane id:43, crtc id:47, tested with the video plane lit
  ```
  The line ends `tested with the video plane unlit`, `untested, so without a page plane`, or, where there is no video plane, `not tested`. A missing test buffer fails its test (`no buffer to test the planes with`).
- **In use.**
  - A direct-to-plane video goes on the video plane only (`FindVideoAndGuiPlane()`). A video that plane does not take, or any video while the GUI plane's format has no alpha (`GUI plane format ... cannot do alpha blending`), is drawn with OpenGL ES; the check runs when the renderer is chosen (`CRendererDRMPRIME::Create()`). The page goes on the page plane.
  - In the first commit after a choice of roles, every plane of the device other than the GUI plane, a video plane showing video and a page plane given a page in that commit is switched off, on amdgpu only those on the old and the new crtc. While only a video shows, with no control, dialog or overlay visible, the GUI plane is switched off too, except on amdgpu.
  - The roles hold for as long as the window exists. Only the GUI framebuffer of a 10-bit video drawn with OpenGL moves to another plane, see below.
- **Mode changes.** A change of the display mode that keeps the GUI's size, such as a change of the refresh rate alone, creates no window, so it keeps the roles and logs no new `Using gui plane` line. The roles' inputs do not depend on the refresh rate; the test ran with the mode of the window's creation and is not repeated.
- **Setting changes.** A change of the PRIME decoder or the PRIME render method setting creates a new window at once, which chooses the roles again and logs a new `Using gui plane` line; "Limit GUI size", which holds with "Direct To Plane", takes effect or ends at the same moment. While a direct-to-plane video, a page's video on the video plane, a page on the page plane or a video drawn with OpenGL shows, the change waits and is applied once they are gone. Until then the page layers, the DRM PRIME renderer and the formats offered to a V4L2 request decoder keep the choice the roles were made with, so a page stays on its plane, a page's video on the video plane, and a video started meanwhile gets the renderer of the roles in force. A change that leaves the choice as it is, such as the decoder toggled under "EGL", creates no window. Loading a profile whose two settings give another choice counts as such a change, at the login screen and at a profile switch. After the new window, the web engine restarts where a video plane has come or gone.

Consequences for every user on GBM, from the code:
- **10-bit OpenGL output can move to another plane.** A renderer that draws a 10-bit video with OpenGL asks for a 10-bit output (`SetVideoOutput()`), and the output surface is rebuilt in a 10-bit format the GUI plane lists. Where the GUI plane lists none and no direct-to-plane video shows, the surface is rebuilt in a 10-bit format another plane of the crtc takes, the GUI framebuffer goes on the first such plane (`CDRMUtils::FindOutputPlane()`), and the GUI plane is switched off; at the video's end the output returns to the GUI plane. A window created during the move keeps the output on such a plane, and the roles are chosen again when the output returns. Where no plane takes a 10-bit format, Kodi logs `failed to choose EGL config for 10-bit`, and the output stays at 8 bit. This holds for every video drawn with OpenGL, among them software-decoded, VAAPI and NVDEC video and video drawn with the PRIME render method "EGL", for an HDR slideshow, and for HDR in RetroPlayer, which logs "The display has no 10-bit output for HDR" where the output stays at 8 bit. On the Allwinner H618 (display engine DE33) the GUI plane is the VI layer with "EGL", which lists 10-bit formats, and a UI layer with "Direct To Plane", which lists none; there the output moves to the VI layer, the video plane.
- **Direct-to-plane video takes only the video plane's formats.** The AFBC layouts Kodi asks a V4L2 request decoder for (`SetV4L2RequestDrmFormats()`, with an FFmpeg that takes the `drm_formats` option), the formats offered to a page's video, and the direct-to-plane check use the video plane alone. A format or modifier only another plane offers is drawn with OpenGL ES. On the Rockchip RK3568 (VOP2) the video plane is an Esmart window, so the AFBC-only YUV formats of the Cluster windows (YUV420_8BIT, YUV420_10BIT, YUYV, Y210) are not offered. The RK3568 decoders deliver linear NV12 and, with rkvdec support that is not yet in mainline Linux, NV15, NV16 and NV20; the Esmart windows list all four.
- **A page plane can narrow the video plane.** Where the plane with the most YUV formats admits no page plane but another YUV plane does, that one shows all direct-to-plane video, for every user. None of the plane tables read has that shape.
- **The GUI may sit on an overlay plane from the first frame.** With "Direct To Plane", where the primary plane is the bottom plane and has the most YUV formats, it becomes the video plane and the GUI goes on a plane above it, while the primary is off as long as no video shows. By reading the kernel's plane tables this is the case on vc4 (Raspberry Pi) and on i915 from Skylake on. Neither has been run.
- **A third plane is reserved.** The page plane is off while no page shows, also where something lit it before Kodi started.
- **Kodi restores the planes' `zpos` when it exits.** `CDRMAtomic` records the level of every plane with a mutable `zpos` when it sets up the device, before Kodi writes any, and `CDRMAtomic::DestroyDrm()` commits those levels in one atomic commit before the original crtc mode is restored (`RestoreOriginalMode()`). A failure logs `restoring the zpos levels failed`. After a crash the levels stay as Kodi set them.
- **Each test costs two dumb buffers** of the mode's size, freed at once, at every new window that has a video plane: 7.9 MiB and 3.0 MiB at 1920x1080, 31.6 MiB and 11.9 MiB at 3840x2160. On drivers that take dumb buffers from CMA this is a momentary CMA allocation.

**Pages on the planes.** `CPageLayersGbm` reports page planes (`PageLayerCaps::planes`) and page video on Kodi's video layer (`pageVideoOnVideoLayer`) together, where the roles have a page plane. The capabilities hold for as long as the window exists. The page goes on the page plane with its next buffer; until then, and whenever it cannot go there, it is composed:
- with no page plane, outside the media window where no video control shows, or while a video drawn with OpenGL shows;
- when the page plane refuses a setup. Each new setup (plane, format, modifier, buffer size, destination) is tested once, and a refusal logs `CPageLayersGbm: plane ... refuses a page of ...`. A page video that holds the video layer keeps it; the page then lies in the GUI framebuffer, whose hole above the video stays transparent.

While a page is on its plane, Kodi's GUI clears to transparent, as it does above a video on the video plane, so that the page shows through. Outside a media window a shown page goes on its plane while a visible video control shows, such as Estuary's video window behind Home (`Player.HasWebView`), the web player's page and an HbbTV application's page alike; a composed page is drawn only in a media window.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.3. Input
Kodi keeps the input; the engine gets only what Kodi forwards through its Wayland seat.

- **Keyboard.** While a view is shown, Kodi asks the web view manager's key router for each key whether it belongs to the page or to Kodi, or is to be held until its release or a long press. A key for the page goes to the engine as a `wl_keyboard` event with its evdev code. The keymap is the libinput keyboard layout setting.
- **Remotes.** Keys that reach Kodi as actions (HDMI-CEC, LIRC, the event server, JSON-RPC `Input.*`) and that the key router gives to the page go through `IWebBackend::SendKey()` as evdev keys (`WebRemoteKeys.cpp`): the arrows, OK as `KEY_ENTER`, Back as `KEY_BACK`, page up and down, channel up and down as `KEY_CHANNELUP` and `KEY_CHANNELDOWN`, info as `KEY_INFO`, next and previous as `KEY_NEXTSONG` and `KEY_PREVIOUSSONG`, the digits, play as `KEY_PLAY`, play/pause, pause as `KEY_PAUSECD`, stop as `KEY_STOPCD`, fast forward, rewind, and the color keys as `KEY_RED`, `KEY_GREEN`, `KEY_YELLOW` and `KEY_BLUE`. A page gets the key of the button that was pressed; Kodi's keymaps decide only for a button that stands for no remote key. In the web player's window Back and Stop go to the page, and the web OSD is the way out of the page; Kodi keeps the keys the `FullscreenWeb` keymap section binds, the built-in commands, the volume and mute. A remote's play key does not reach the page ([section 6](#6-known-limitations-and-open-problems)).
- **Pointer and touch.**
  - Kodi draws the pointer.
  - Within the page's area, mouse moves, the left, right, middle, side and extra buttons and the wheel go to the page as `wl_pointer` events. Touch goes as `wl_touch` events.
- **Text.**
  - The engine reports a focused text field through `text-input-v3`. In a web app, Kodi's keyboard opens when OK is pressed on an editable field (`CWebPlayer::DeliverKey()`) or the field is tapped or clicked (`OnViewTextField()`). Its text goes into the field as a text-input commit, in any frame. The keyboard's confirm button is labelled by the field's enter action and does it: the field's `enterkeyhint`, else Next where its form holds a later text field, Search for a search field, Done for a multi-line field and Go otherwise. Go, Search and Send send Enter after the text, on the same connection; Next and Previous move the focus to the next or previous text field; OK and Done send nothing.
  - On GBM, Kodi opens its keyboard only where no keyboard with letter keys is attached (`CLibInputHandler::HasKeyboard()`). On the Wayland window system it always opens it.

The **[HbbTV design](../design/hbbtv/README.md#keys)** describes how keys are shared between an HbbTV application and Kodi.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.4. Audio, video and DRM
- **Decoding.** The engine decodes a page's audio and video itself, with GStreamer. The engine client installs two GStreamer sinks of its own, `kodiaudiosink` and `kodivideosink`, which hand the decoded media to Kodi over the sockets above. Each sink is used only where its socket exists; otherwise the engine plays audio through GStreamer's default sink and draws video into the page.
- **Audio.** `CWebAudioServer` serves the audio socket from backend start to stop. Each sink becomes a stream of Kodi's audio engine (`IAE::MakeStream()`):
  - PCM, interleaved, in the encodings Kodi offers;
  - AC3, E-AC3 and DTS as IEC 61937 bursts, at the rates Kodi passes through, for a passthrough stream (`CAEPackIEC61937::Unpack()`). The audio engine takes a passthrough stream only while no other stream plays.
- **Video.** On GBM with OpenGL ES, atomic DRM and "Direct To Plane", `CWebVideoServer` (`kodi-web-video.h`) offers the sinks the video plane's formats and modifiers and a dma-heap that scans out. The sink takes them as DMA DRM caps and sends its decoded frames as dma-bufs.
  - Frames go to the video plane only while the web view manager grants the view Kodi's video layer; Kodi holds up to three. The web player's view is granted the layer for as long as the player offers it, shown or not (`CWebViewManager::SetPlayerView()`); any other view only while it is shown.
  - The sink tells Kodi where on the page its video shows, and the page leaves a transparent hole there.
  - Each sink names its view in HELLO. Kodi offers the plane only to a sink whose identifier is the current identifier reported for the view holding Kodi's video layer; the channel reports identifiers with `view.video`.
  - Elsewhere, and for a sink offered no format, the engine draws the video into the page.
- **Under HbbTV.** The video below an HbbTV application is Kodi's own playback of the channel. The **[HbbTV design](../design/hbbtv/README.md#picture)** shows the layers.
- **Media state.** The engine client reports the state of a page's media (`media.state`: video, audio, paused). The web player takes it as its playback state, and Kodi's features that follow a web app's media read it: JSON-RPC and the UPnP renderer's transport state, CEC's standby rule, and on Android the media session. The engine has no request to pause a page's media (`IWebBackend::SetViewMediaPaused()` answers false), so CEC's pause on deactivation leaves a page as it is. UPnP's Play and Pause send the page its play/pause key.
- **Software decoding.** With "Allow software decoding" off, the engine client marks H.264, HEVC, MPEG-4 Visual, VP8, VP9, AV1 and Theora as needing hardware decoding, so a page cannot pick a software decoder for them.
- **Key systems.** Kodi names no key systems of its own on Linux (`PLATFORM_KEY_SYSTEMS` is false). Pages get those the engine offers.
- **CDM.** Kodi takes the Widevine CDM that inputstream.adaptive uses (its `DECRYPTERPATH`, as inputstreamhelper installs it) and names the directory in `KODI_WEB_CDM_DIR`. The engine client looks for `libwidevinecdm-vendor.so`, then `libwidevinecdm.so`, and hands it to the engine as `WPE_WIDEVINE_CDM_PATH`. Whether the engine then has Widevine is what it reports as "a CDM from Kodi".
- **HbbTV and DRM.** "Allow DRM-protected video" shows only where the engine reported a CDM from Kodi, and HbbTV applications get key systems only while it is on.

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

### 1.5. Source files

| Part | Files |
|---|---|
| Backend, `CreateWebBackend()` | `xbmc/web/wayland/WebBackendWayland.h`, `WebBackendWayland.cpp` |
| Engine add-on | `xbmc/addons/WebEngine.*`, `addons/kodi.webengine.bridge/addon.xml` |
| Audio and video sockets | `xbmc/web/wayland/WebAudioServer.*`, `WebAudioSink.*`, `WebVideoServer.*`, `kodi-web-audio.h`, `kodi-web-video.h` |
| Wayland host, bridge protocol | `xbmc/platform/linux/waylandhost/`, `protocol/kodi-bridge-v1.xml` |
| Message channel | `xbmc/web/WebChannel.*`, `WebChannelStream.*` |
| Page layers, GBM | `xbmc/windowing/gbm/PageLayerGbm.*` |
| Page layers, composed | `xbmc/windowing/linux/PageLayerComposed.*`, `xbmc/rendering/gles/PageDrawerGLES.*` |
| Plane roles | `xbmc/windowing/gbm/drm/DRMPlaneStack.*`, `DRMUtils.*` (`FindGuiPlane()`), `DRMAtomic.*` (`TestPlaneRoles()`) |
| Page video on the video layer | `xbmc/web/WebPageVideo.*`, `xbmc/cores/VideoPlayer/Buffers/PageBufferDRMPRIME.h` |
| Build | `cmake/modules/FindWaylandServer.cmake`, `cmake/treedata/optional/common/waylandserver.txt` |
| HbbTV polyfill | `cmake/scripts/common/HbbTVPolyfill.cmake`, `tools/depends/target/orb-polyfill` |

**[back to top](#table-of-contents)** | **[back to section top](#1-what-it-is)**

## 2. Build
The backend is built for the GBM and Wayland platforms. X11 and webOS builds have no web view backend.

The Wayland server libraries are an optional dependency. The `ENABLE_WAYLANDSERVER` switch takes Kodi's usual values: `AUTO`, the default, uses them where found; `ON` stops configure without them; `OFF` leaves them out. They need:
- `wayland-server` 1.20 or later and `wayland-scanner`;
- `wayland-protocols` 1.24 or later, for the linux-dmabuf, presentation-time, text-input-unstable-v3 and xdg-shell descriptions.

Configure a GBM build with web views:
```
cmake ../kodi -DCORE_PLATFORM_NAME=gbm -DAPP_RENDER_SYSTEM=gles -DENABLE_WAYLANDSERVER=ON
```

The configure summary says `WAYLANDSERVER enabled: Yes` or `No`.

With them, and with `memfd_create()` (`HAVE_LINUX_MEMFD`):
- `HAS_WEB_BACKEND` is defined, and the backend, the Wayland host, the web player and the web OSD are compiled. The audio server is compiled with the backend, the video server only for OpenGL ES.
- The HbbTV polyfill is downloaded and assembled by CMake into `system/hbbtv`. It is ORB at the commit pinned in `tools/depends/target/orb-polyfill/ORB-POLYFILL-VERSION`, with Kodi's patches. Assembling it needs CMake and `patch` only.

Without them, the backend, the Wayland host, the web player and the web OSD are not compiled. The page layers and the plane roles of [section 1.2.1](#121-display-planes-on-gbm) are compiled and used anyway. The shared web view, web app and HbbTV sources, and the default content filter lists (`system/contentfilterlists.xml`), are built and installed too and stay inert without a backend.

> [!NOTE]
> Page layers exist only for OpenGL ES (`APP_RENDER_SYSTEM=gles`). A GBM or Wayland build for OpenGL compiles the backend but shows no web view ([section 3](#3-runtime-requirements)).

**WPE WebKit** with the changes [section 3](#3-runtime-requirements) names is the `kodi-web-views` branch of <https://github.com/dangowrt/WebKit>: release 2.54.3 with one commit for each patch of the wpewebkit package the runs of [section 5](#5-what-was-verified) used. Configured as that package configures it:
```
git clone --depth 1 -b kodi-web-views https://github.com/dangowrt/WebKit.git
cmake -S WebKit -B build-webkit -G Ninja \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DPORT=WPE \
	-DBWRAP_EXECUTABLE=/usr/bin/bwrap -DDBUS_PROXY_EXECUTABLE=/usr/bin/xdg-dbus-proxy \
	-DENABLE_ACCESSIBILITY=OFF -DENABLE_API_TESTS=OFF -DENABLE_BUBBLEWRAP_SANDBOX=ON \
	-DENABLE_INTROSPECTION=OFF -DENABLE_DOCUMENTATION=OFF -DENABLE_WEB_CRYPTO=ON \
	-DENABLE_ENCRYPTED_MEDIA=ON -DENABLE_EXTERNAL_CDM=ON -DENABLE_JOURNALD_LOG=OFF \
	-DENABLE_MINIBROWSER=OFF -DENABLE_WPE_LEGACY_API=OFF -DENABLE_WPE_PLATFORM=ON \
	-DENABLE_WPE_PLATFORM_WAYLAND=ON -DENABLE_WPE_PLATFORM_DRM=ON -DENABLE_SPELLCHECK=OFF \
	-DENABLE_SPEECH_SYNTHESIS=OFF -DENABLE_TOUCH_EVENTS=ON -DENABLE_JIT=ON -DENABLE_C_LOOP=OFF \
	-DENABLE_WEBGL=ON -DENABLE_VIDEO=ON -DUSE_ATK=OFF -DUSE_LIBBACKTRACE=OFF -DUSE_LIBHYPHEN=OFF \
	-DUSE_LIBSECRET=OFF -DUSE_SOUP2=OFF -DUSE_JPEGXL=OFF -DUSE_WOFF2=OFF -DUSE_AVIF=OFF \
	-DUSE_LCMS=ON -DUSE_SYSTEM_SYSPROF_CAPTURE=OFF
cmake --build build-webkit
cmake --install build-webkit
```
The package turns the JIT on for x86_64, aarch64, riscv64 and hard-float armv7; elsewhere it configures `-DENABLE_JIT=OFF -DENABLE_C_LOOP=ON`. With the legacy API off, WPE WebKit needs neither libwpe nor wpebackend-fdo.

**The engine add-on** is built and installed separately, as its own repository describes: its `addon.xml` where Kodi finds add-ons, and its program where Kodi finds a binary add-on's library. The program must speak the `kodi_bridge_v1` protocol and the version of the channel Kodi speaks; the protocol and the two socket headers are Kodi's files.

**[back to top](#table-of-contents)**

## 3. Runtime requirements
- **A web engine add-on for Linux**, installed and enabled, and chosen in **Settings > System > Web > Web engine** where several are. Kodi built with `ADDONS_CONFIGURE_AT_STARTUP` (the default on Linux) offers at its next start to enable an engine add-on a package has installed.
- **WPE WebKit 2.x** and GStreamer, as the client was built against.
- **A DRM render node.** Without one the backend does not start and logs `no render device for the web engine`.
- **A page layer:** GBM or Wayland, with OpenGL ES.
- **For page video on the video plane:** GBM with atomic DRM, a page plane in the roles ([section 1.2.1](#121-display-planes-on-gbm)), the PRIME render method "Direct To Plane", and an engine that reports video to Kodi.
- **For DRM-protected video:** inputstream.adaptive with a Widevine CDM, and an engine that loads it.
- **A WPE WebKit with these changes** for page video on Kodi's video plane and a Widevine CDM from Kodi. These need a WPE WebKit carrying changes that are not in WPE WebKit 2.54 as released, as the `kodi-web-views` branch of <https://github.com/dangowrt/WebKit> does ([section 2](#2-build)). They were verified with the tested distribution's wpewebkit package, which carries the same changes ([section 5](#5-what-was-verified)).
- **For WPE WebKit's sandbox and network:** bubblewrap, xdg-dbus-proxy and a GIO TLS module (glib-networking).
- **For page media:** GStreamer 1.28 with its base libraries, gst-libav, and the plugins app, audioconvert, audiofx, audioparsers, audioresample, autodetect, gio, interleave, isomp4, matroska, opengl, opus, opusparse, playback, subenc, typefindfunctions, v4l2codecs, video4linux2, videoconvertscale, videoparsersbad and volume, as the tested distribution's package depends on them.

Where the add-on's program is not found, Kodi logs `ADDON: Could not locate ...` and starts no engine; a view is then reported unavailable, `no web engine add-on is active`. A program that is found but cannot be run exits with code 127; Kodi logs its wait status, `the web engine (pid ...) ended with status 32512`, and ends the views as for any engine exit.

Without a page layer, or with "Show web pages" off, Kodi shows no web view:
- there is no "Web apps" item on Home, as `System.SupportsWebApps` is false;
- a web app asked to run logs that web apps are not available.

The HbbTV settings follow whether a backend exists, not whether a page layer does: on a window system without a page layer they still show while a backend runs.

**[back to top](#table-of-contents)**

## 4. Using it
**The web client.** **Settings > System > Web** (only in builds with the backend):

| Setting | Default | |
|---|---|---|
| Show web pages | on | off: no backend |
| Start the web client ahead of use | on | starts the engine before the first view |
| Web engine | the engine add-on, where exactly one is enabled | shown from the Advanced settings level |

**Web apps.** Kodi ships no web app. With a page layer, Estuary's Home has a "Web apps" item that lists the web apps; Estuary's skin settings can hide it. A web app plays as a page in the web player, full screen. The web OSD offers back, forward, reload and close above the page. Each web app has its own settings, among them "Allow DRM-protected video" and "Allow software decoding", and its own storage profile, named by its add-on id under `special://profile/webdata`. Uninstalling a web app with its data clears that storage.

**HbbTV.** HbbTV needs a PVR add-on that delivers a channel's Application Information Table. It can do so as a stream of type `PVR_CODEC_TYPE_AIT`, or as the URL of an XML AIT in the stream property `PVR_STREAM_PROPERTY_AITURL` (`aiturl`). The settings are in **Settings > PVR & Live TV > Playback > HbbTV**:

| Setting | Default | On Linux |
|---|---|---|
| Enable HbbTV applications | off | shown |
| Start HbbTV applications automatically | off | shown |
| Content filter lists | `easyprivacy` | shown |
| Allow DRM-protected video | on | shown where the engine reported a CDM from Kodi |
| Allow software decoding | off | shown from the Advanced settings level |
| Clear HbbTV application data | action | shown from the Advanced settings level |

The **[HbbTV design](../design/hbbtv/README.md)** describes how an application starts (the red key, the OSD button, `PVR.HbbTVLaunch()`) and how keys are shared between the application and Kodi.

**HbbTV web apps.** A web app whose manifest has an `<hbbtv/>` element runs its page as an HbbTV application. It uses the same bridge and polyfill, without a channel.

Such a web app *covers* a broadcast application by the ids its `<hbbtv/>` element names: with an `orgid` and an `appid`, the application with both of those ids; with an `orgid` alone, every application of that organization; with an `appid` alone, none. A web app whose `<hbbtv/>` element names no ids covers the application whose page is one of its start URLs, where no web app names the signaled application. The red button then opens that application with the web app's view setup, the same as Web apps does: its storage profile, user agent, scripts, content filters and lists and DRM setting (`CPVRHbbTV::ApplicationView()`). The web app's own settings replace the HbbTV settings Content filter lists and Allow DRM-protected video for it, and its data belongs to the web app: "Clear HbbTV application data" leaves it, and uninstalling the web app with its data discards it. Where two enabled web apps cover one application, neither covers it: the application opens with the HbbTV settings, and a notification names both web apps. An `orgid` that does not fit in 32 bits or an `appid` that does not fit in 16 makes the web app cover no application; the log says so.

The two ways in differ in two things, and only while they last:
- While a content filter list of the web app is not ready, Web apps waits for it with a progress dialog. The red button does not open the application, shows a notification, and opens it on a later press once the list is ready. Automatic start does the same.
- Where the engine takes its CDM from Kodi and a newly installed Widevine CDM has not been handed to it, Web apps hands it over before it opens. The red button shows a notification asking to open the application from Web apps once. The offer to install Widevine is made by Web apps only.

Either way the application never runs without the web app's content filter lists, or with an engine that lacks the CDM Kodi has installed. An application that a covered application starts with `Manager.createApplication`, or reaches by navigation, keeps the view and the setup of the application that started it. Unit tests cover all of it; what ran on a board is in [section 5](#5-what-was-verified).

**[back to top](#table-of-contents)**

## 5. What was verified
The historical runs below used two kinds of build of Kodi, both built in
the distribution the setup table names. Each result names its kind. They
remain useful for the detailed observations, but do not by themselves
describe the final published revision:
- **A**: this web view code at an earlier revision, with build fixes only. It arranges the planes dynamically, searching for a page plane while a page shows, and has none of the other changes of B.
- **B**: a downstream build that carries this web view code at several revisions, at first with the dynamic arrangement and later with the plane roles of [section 1.2.1](#121-display-planes-on-gbm), together with changes that are not part of it: GBM output handling (output selection on a cold boot and switch-off at exit, deferred framebuffer removal, a fallback to OpenGL ES after a commit refused at run time, a fallback to the preferred mode), and other ways of presenting a web app's play to Kodi's existing features. Its revisions differ in which of these they carry.

| Item | Setup |
|---|---|
| Operating system | OpenWrt SNAPSHOT; Linux 6.18.68 where recorded |
| Kodi | 23.0-ALPHA1; 22.90.701 on the X98H and the R5C |
| Engine | WPE WebKit 2.54.3 with the patches of that distribution's wpewebkit package. Among them are the external Widevine CDM (`WPE_WIDEVINE_CDM_PATH`), the hole punch of Kodi's video sink and its dma-heap, text-input-v3 fixes, the remote's OK and select keys, the HbbTV XHTML type and the content filter compile progress |
| Engine client | The WPE WebKit client at several revisions; the later runs at the one that speaks this code's protocol |
| Window system | GBM, OpenGL ES |

**Boards:**
- **Amediatech X98H TV box**, Allwinner H618 (display engine DE33, Mali-G31 on Panfrost, Cedrus decoder), 2 GB. Displays: a 1024x600 screen, and an HDMI receiver at 1920x1080 and 3840x2160.
- **Raspberry Pi Compute Module 4**, BCM2711 (vc4), at 3840x2160.
- **FriendlyARM NanoPi R5C**, Rockchip RK3568 (VOP2, Mali-G52 on Panfrost), at 3840x2160 and 1920x1080. Kodi ran there with the plane roles and direct-to-plane video; no web view was opened on it.

The final published revision, `104d67f72e14f390918a841180fba6b697d98ccc`,
passed its functional board run on the X98H and a Radxa ROCK 5B
(Rockchip RK3588). Its R5C image separately passed the protected-video
I-121 check, with video reaching the NV12 plane, a licence HTTP 200
response and no hole-punch warning. On 2026-12-30, the final kitchen-TV
NanoPi R5C image passed RAI Play, La7 Play, YouTube TV, multiple PVR
channels and switching between them. The older tables below retain their
revision-specific labels and results.

**Web views on the X98H (H618):**

| Check | Build | Result |
|---|---|---|
| Web app page alone, view modes normal and stretch 4:3 | A | pass |
| Page video of a web app on the video plane | A | pass for a view opened fresh: video NV12 on plane 33, page on 43 above it, GUI on 39 on top; a view re-entered did not show it |
| HbbTV over a live HLS channel: pvr.iptvsimple, patched for an `ait-url` channel attribute, and the ARD start application | A | AIT taken, autostart, the red key from an emulated keyboard, broadband video from the portal: pass. Back from a portal item, the broadcast's audio and video resumed after 4.27 s; its picture stayed behind the page |
| HbbTV page over a broadcast, resolution change to 1280x720 and back | A | the page and its hole followed the screen size |
| Screenshots | A | they miss a page on a plane and a page's video on the video plane |
| A web app with `<hbbtv/>` covering a channel's application (organization 19, application 1) | B | covered with both ids, with the organization alone, and with no ids and the application's page as start URL; not with the application id alone, another application id or another organization. The covered application opened in the web app's storage profile, with its user agent, scripts and content filter lists; an application it started with `Manager.createApplication` kept the view |
| Fast forward and rewind, as Kodi actions over JSON-RPC | B | reach the page |
| Kodi's keyboard for a page's text field | B | used for a login and a search |
| Widevine, YouTube as a guest | B | licenses answered, video on the video plane, no dropped frames. Widevine for WebM (VP9) was refused by the engine build |
| Content filter lists, YouTube | B | the content blocker refused ad and tracking requests |
| Audio | B | page audio through Kodi's audio engine to HDMI |
| Display off while a page plays | B | pass |
| Kodi Home and back with page content above a playing page video | B, before the roles | on return the page did not go back onto a plane above the video; with YouTube the screen stayed black. The plane roles keep the page plane over Home; that sequence has not been run with them |

**The plane roles, Kodi without a web app,** build B with the roles. The X98H at 1024x600 and 1280x720, the R5C at 3840x2160 and 1920x1080:

| Check | X98H (H618) | R5C (RK3568) |
|---|---|---|
| Roles at start, `tested with the video plane lit` | GUI 39 (AR24, linear), video 33, page 43, crtc 47 | GUI 57 (AR24 with an AFBC modifier), video 45, page 33, crtc 69 |
| `zpos` of video, page and GUI | 0, 1, 2 | 0, 1, 5 |
| A plane lit before Kodi | | plane 33, lit by the boot splash, off after Kodi's first frame |
| Direct-to-plane H.264 | NV12 on the video plane | NV12 on the video plane |
| Direct-to-plane HEVC 10-bit | YUV420_10BIT with an AFBC modifier on the video plane | NV15 on the video plane |
| Software-decoded HEVC 10-bit | 8 bit, `failed to choose EGL config for 10-bit` | a 10-bit output surface on the GUI plane |
| Only video showing, on-screen debug info off | | GUI plane off |
| Refresh rate switch alone, 50 and 60 Hz | | roles kept, no new `Using gui plane` line |
| Resolution switch | one new line with the same ids | one new line with the same ids |

Kodi logged no allocation failure across the repeated 3840x2160 mode switches on the R5C.

**On the Raspberry Pi CM4,** build B, with the package kodi 23.0 alpha 1: two web apps with `<hbbtv/>` and viewports of 1280x720 and 1920x1080, shown at 3840x2160 and laid out at device pixel ratios 3 and 2. No page video, HbbTV over a channel, or DRM was run there.

**The plane roles with a web app, on the X98H,** build B with the roles, read from the planes' state and the log and not judged by eye: a page on plane 43 with its video as NV12 on plane 33 and the GUI on 39; at Home planes 33 and 43 off; after the return the video on 33 again and the page playing on; the next title of the page on 33. In that build a title that started while the web app was behind Home did not get the video plane, also after the return; there the layer was withdrawn from a hidden web app. With this code the web player's view keeps the layer while it is hidden, which is covered by unit tests and has not run on a board.

**Build and unit tests on the host,** x86-64, GBM with OpenGL ES. The
recorded host revision was built and its `kodi-test` run: 8633 ran, 8537
passed, 96 skipped, none failed. Among them are the table tests of
`ChoosePlaneRoles()`, with rows for the H618 and the RK3568 taken from the
plane properties read on those boards, and of the web view manager. Build
B's tree with the plane roles gave 8441 ran, 8347 passed, 94 skipped, none
failed. Kodi itself was not started on the host.

**Not verified:**
- the final published revision's complete feature matrix on hardware: the
  detailed board observations above include historical revisions, while
  the final board run covered the cases recorded in the final evidence
  paragraph;
- a web app's video behind Home and Estuary's other windows, on any board;
- 10-bit OpenGL output on the H618 with the render method "EGL", its move to another plane with "Direct To Plane", the `zpos` restored at exit, and a change of the PRIME decoder or render method setting, idle and during playback, on any board;
- the engine as an add-on, and Kodi's offer to enable it;
- the plane roles with a web view on the RK3568, and on any board by eye; a refresh rate switch during page playback; the CMA cost of the role test;
- the GUI on an overlay plane from the first frame on vc4 and i915, which is from reading only; legacy DRM;
- the UPnP renderer, CEC standby and the media session following a page's media;
- the Wayland window system, and so composed pages there;
- a web view on the R5C, any x86 GPU, and amdgpu;
- a real remote (IR or CEC), the pointer, touch, and headphone output;
- AC3, E-AC3 and DTS passthrough, which no receiver in the runs took;
- more than one view at once, `PVR.HbbTVLaunch()` and the OSD button;
- "Allow software decoding" off, a changed CDM ending the engine, and a missing engine program;
- clearing a web app's storage on uninstall, and "Clear HbbTV application data";
- two web apps covering one HbbTV application, and the red button waiting for a covering web app's content filter lists or CDM;
- the text input rules of [section 1.3](#13-input);
- Netflix and Prime Video with DRM, which never played;
- more than one display, and display hot-plug.

**[back to top](#table-of-contents)**

## 6. Known limitations and open problems
**From the code:**
- **Default settings compose pages.** The PRIME render method defaults to "EGL", so pages are composed and their video is drawn by the engine until a user selects "Direct To Plane".
- **Only GBM and Wayland with OpenGL ES** show web views. X11, OpenGL builds and webOS show none.
- **Wayland window system.** Pages are always composed there, and their video is drawn by the engine.
- **Plane roles** ([section 1.2.1](#121-display-planes-on-gbm)), also in builds without web views, with "Direct To Plane" selected: direct-to-plane video only in the video plane's formats; a third plane reserved, which can narrow the video plane; on vc4 and i915 the GUI on an overlay plane from the first frame; the planes' `zpos` as Kodi set them after a crash. Where the display refuses the lit test, the video plane's ability to show a video with the page and GUI planes lit is unproven; a video it does not take is drawn with OpenGL ES, and a page it refuses is composed.
- **Roles and test of the window's creation.** A mode change that keeps the GUI's size keeps the roles, and the test result of the mode it ran with is kept across a refresh rate change without a new test.
- **A refused page setup** stays composed for as long as that setup lasts, and a page setup accepted at one refresh rate is not tested again at another.
- **A window that cannot be created after a setting change.** A change of the PRIME decoder or render method setting creates a new window, and a failure there is handled like one after a resolution change: the result is not checked, the roles stay as they were, and nothing tries again.
- **A setting change while a video starts.** A Direct To Plane renderer holds the planes from its first picture on. A change of the PRIME decoder or render method setting made by JSON-RPC or an add-on between a video's start and its first picture creates the new window during the start, and a video that started with "Direct To Plane" then shows no picture until it is played again. Changes made in Kodi's settings come before or after that moment. A video opened in the instant after the PRIME decoder is switched off, before the change is taken up, is decoded in software and drawn with OpenGL while the planes still have their "Direct To Plane" roles, until it ends.
- **Two new windows at a stop.** Where a waiting change of the two settings is applied at a video's stop and refresh rate adjustment restores a mode of another GUI size at the same stop, the window is created twice in a row.
- **A refused first commit after a choice of roles** is not retried, so a plane lit before Kodi started can stay lit.
- **Other displays' planes** are switched off in the first commit after a choice of roles, except on amdgpu.
- **A remote's play key that arrives as an action does not reach a page.** A play/pause key from an input device (`KEY_PLAYPAUSE`) goes to the page as a key, and paused and resumed a page on the X98H (build B). For a remote whose button arrives as an action, the default keymaps give it the action play/pause, which `CApplication::OnAction()` turns into play or pause before any window sees it, without the mark of an input; the key router takes only actions from an input (`WebRemoteKeyFor()`). In runs, CEC Play and LIRC play/pause never reached a page.
- **A video sink is answered once.** A sink whose view does not hold Kodi's video layer when it says HELLO is offered no format, even if the layer is later granted to that view; its video stays drawn by the engine (`CWebVideoServer::Reply()`).
- **A web app's page behind Kodi's windows.** A web app's page stays shown for the whole play, and Estuary shows it behind Home and its other windows where its video window is visible (`Player.HasWebView`), with the page's video on the video plane and its sound. That holds on GBM's page plane only: with no page plane, a refused setup, legacy DRM, the Wayland window system or the render method "EGL", the page is drawn only in a media window, while its sound goes on. The picture fills the screen as it did in the web app; a title whose first picture arrives behind Kodi's windows is placed by the last view window. A page behind Kodi's windows keeps the screen on only while its media plays. Another skin shows it where a video window is visible on a condition of its own.
- **Document addresses in the debug log.** With debug logging on, the URL of a document an HbbTV application navigates to appears in `kodi.log`, in the line Kodi's network code logs for every request it makes.
- **Subtitles in HbbTV applications.** Kodi's subtitle setting does not reach HbbTV applications; the bridge reports subtitles as off (`Configuration.getSubtitlesEnabled`).
- **A finite channel stream after an application.** A channel whose stream is a finite file or a finite playlist restarts from its beginning when an application returns presentation to the broadcast.
- **A channel that is not a realtime source** continues from where its demuxer stood when an application returns presentation to the broadcast; the packets queued at the moment the application took over are not shown.
- **No pause request.** The engine cannot be asked to pause a page's media, so CEC's pause on deactivation does not pause a page.
- **Popups are not implemented.** The host answers a popup request (`xdg_popup`) with a protocol error, which ends the engine and with it every view. By reading its source, WPE WebKit 2.54.3 requests none: a `<select>` draws its list inside the page, and context menus, color and date pickers and `window.open()` show nothing. An engine that does request popups needs them in the host first. `wl_shm` buffers are not shown.
- **A `<select>` list and a remote.** By reading, OK opens the list inside the page, but its items react to the pointer only. Not run.
- **A missing engine program** is reported only in the log, and a view opened then is reported unavailable as with no engine add-on.
- **Pages without a viewport** are laid out in screen pixels at the size of their place, at a device pixel ratio of 1. Netflix and Prime Video showed small text at 3840x2160.
- **Screenshots** do not contain a page on a plane or a page's video on the video plane.

**Observed in runs, with build B:**
- **Content filter compile.** The first web app after a change of the client showed nothing for 39.4 s, while the engine compiled the shared list.
- **Performance on the H618.** Navigation in a large web app lagged, CPU-bound. The engine's web process held 604 MB after many web apps had run in one engine, 247 MB for one web app.
- **The play/pause key**, sent by JSON-RPC `Player.PlayPause`, reached a page as `MediaPlay` (key code 250), whether its media played or was paused, so a page that takes `MediaPlay` as play does not pause. Kodi sends `KEY_PLAYPAUSE`; by reading, the default XKB keymap gives that key the meaning "play".
- **Display hot-plug.** Kodi on GBM has no DRM hot-plug listener: after a change of the display, Kodi needs a restart. This is GBM's own behavior.
- **Refresh rate adjustment on a small display** switched the 1024x600 screen to 1920x1080 at each video start and back at the stop: a change of resolution, which creates a new window.

**In other components, as a Kodi developer meets them:**
- The engine build used refuses Widevine for video in WebM, so YouTube's VP9 under DRM is unavailable; MP4 AVC plays.
- YouTube's server held media back from new visitors for a time, which looks like a stalled page.

**[back to top](#table-of-contents)**

## 7. Next steps
1. **Build and run this code** on the H618 and the RK3568 boards, with a web app: its video on the video plane and the page on the page plane, Home and back several times, a refresh rate switch during page playback.
2. **Check the GUI on an overlay plane** on vc4 (Raspberry Pi 4) and i915 (Skylake or later), with and without video, before relying on it.
3. **Run the 10-bit move and the `zpos` restore** on the H618 with "Direct To Plane": a software-decoded 10-bit video logs `Output surface recreated at 10-bit` with the output on the VI layer, and the planes' `zpos` read before Kodi starts and after it exits are equal.
4. **A pause request** for the engine (`IWebBackend::SetViewMediaPaused()`), so that CEC's pause reaches pages.
5. **Page video for more than one view**: tell the views apart on the video socket.
6. **Page video on the Wayland window system**, where pages are composed and the engine draws their video.
7. **Composed pages under OpenGL**: a page drawer for OpenGL, so that OpenGL builds show web views.
8. **Screenshots** of pages on a plane and of page video.
9. **A clearer report of a missing engine program** at start.
10. **Run a real remote, the pointer and touch**, and the UPnP renderer, CEC standby and the media session with a web app.

**[back to top](#table-of-contents)**
