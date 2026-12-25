# HbbTV applications for live TV and radio

**Status:** Proposed

**Author:** ksooo
**Affected areas:** PVR, PVR add-on API, VideoPlayer, guilib, windowing,
input, web, Estuary, build system, macOS, Android, Linux
**Related PRs:** #31473 (proof of concept, not to be merged), #30315
(web apps on the same web view layer)
**Forum thread:** none yet

## Summary

The idea for this feature is to add support for HbbTV to Kodi. HbbTV is
the interactive applications many broadcasters send along with their TV
and radio channels. Every modern TV set runs them, and PVR add-ons can
deliver the signalling to Kodi with a small addition to the PVR add-on
API, so users of Kodi as their TV frontend miss a feature they know
from their TV. Kodi does not become a browser for this: each platform
shows the application in the system's web view above the video, and the
shared code in PVR connects it to the playing channel and to the remote.
The feature is off by default and nothing changes for existing users,
add-ons or skins. Open is whether we start with macOS and Android only,
and without OpenGL ES 2 devices.

## Why

Broadcasters in many DVB countries signal HbbTV applications with their
channels: the "red button" portals, media libraries, restart of the
running programme, programme guides. Every TV set runs them, Kodi does
not, although its PVR add-ons have access to the signalling. Users of
Kodi as their TV frontend benefit.

## What it touches

- **PVR add-on API:** new stream type for the Application Information
  Table (AIT), which lists the applications of a channel.
- **VideoPlayer:** a stream player that hands AIT sections to PVR.
- **PVR:** new component, bridge to the application, key routing, a
  dialog with the remote keys many remotes lack, two settings.
- **guilib / windowing:** a top layer that keeps Kodi's GUI visible
  above a platform window on top of Kodi; a restriction of the full
  screen video rectangle.
- **input:** long press lookup and execution by keysym.
- **web:** a layer of web views with one backend per platform, shared
  with web apps (#30315), and its key router.
- **Build system:** builds the browser side from a pinned version of
  the [ORB](https://github.com/OpenRedButtonProject/Orb) polyfill
  (Apache-2.0), downloaded like other dependencies.
- **Platforms:** web view backends for macOS (WKWebView), Android
  (system WebView) and Linux (WPE WebKit in its own process, a client
  of Kodi's Wayland compositor).

## What breaks

Nothing for existing users. The feature is off by default and its
settings are hidden on platforms without an engine.

- PVR add-on API 9.2.1 to 9.3.0: one new stream type, existing add-ons
  keep working.
- Skins: one new dialog (`DialogPVRRemoteKeys.xml`). Skins without it
  do not get the dialog and keep Kodi's handling of Select. An
  application then ends with a channel switch or `PVR.HbbTVClose`.
- Keymaps: live TV and radio keep Kodi's keymaps. A running
  application gets a key, a colour key included, when its key set
  holds it and Kodi shows nothing above it. Without one, the red key
  starts the channel's autostart application while HbbTV is enabled
  and Kodi shows nothing above the picture, ahead of the action a
  user keymap binds red to in the fullscreen windows. A red key bound
  to `ShowGUI`, `ToggleFullScreen`, `PlayPause`, `CECToggleState` or
  `CECStandby` runs that action and starts nothing, as Kodi takes those
  before a window sees them, and a bookmark action runs as well.
  Otherwise the key does what the keymaps say.
- While an application runs, holding Select opens the remote keys
  dialog instead of Kodi's long press action for Select (the channel
  OSD in live TV). Without a running application nothing changes.
- Privacy: a running application talks to the broadcaster's servers.
  Starting applications automatically on channel switch is a second
  setting, also off by default.

## Open questions

1. The Windows backend (WebView2) is verified in a virtual machine
   only. Is shipping it with macOS, Android and Linux acceptable?
2. The top layer needs OpenGL or OpenGL ES 3. Is leaving out ES 2
   devices acceptable?

## Proposal

### Building blocks

Kodi does not implement a browser. Each platform contributes a web
view *backend*: the system's web view, or WPE WebKit on Linux. HbbTV
applications and web apps (#30315) are both features on top of the
same layer of web views. Everything else is shared.

```mermaid
flowchart LR
  subgraph addon [PVR add-on]
    AIT[AIT stream]
  end
  subgraph core [Kodi core, shared]
    VP[VideoPlayer<br>AIT stream player]
    HBB[CPVRHbbTV<br>applications of the channel]
    BR[Bridge<br>view owner, JSON requests]
    WVM[CWebViewManager<br>views and owners]
    KR[Key router]
    PVR[PVR manager]
    GUI[GUI in top layer]
  end
  subgraph platform [Platform]
    ENG[Backend<br>IWebBackend]
    WV[Web view<br>application + ORB polyfill]
  end
  AIT --> VP --> HBB
  HBB -- open / close view --> WVM --> ENG --> WV
  WV -- request --> ENG --> WVM --> BR --> PVR
  ENG -- key --> WVM --> KR
  KR -- application --> WV
  KR -- Kodi --> GUI
```

- **`CPVRHbbTV`** (PVR component) knows the applications signalled for
  the playing channel and opens the view of a launched application. It
  forgets them, and closes a running application, when the AIT stream
  closes.
- **`IWebBackend`** (`xbmc/web`) is the only interface a platform
  implements, see [Web view layer](#web-view-layer).
- **`CWebViewManager`** (application component) holds the backend of
  the build and hands each view's events to the view's *owner*.
- **ORB polyfill** provides the HbbTV/OIPF JavaScript objects inside
  the application document and turns their calls into JSON requests.
- **Bridge** owns the view of a running application and answers those
  requests. Channel, channel list, components, video rectangle, volume,
  key set, text input and application lifecycle map onto Kodi; the
  rest gets a static default answer.
- **Key router** decides per key press between application and Kodi,
  asking HbbTV's key policy.

### Web view layer

A *view* is one page with its own id. It is opened with an owner, the
feature it belongs to, and a setup the backend applies before the first
load: storage profile, placement, user agent, viewport, document-start
scripts, transparency, the page request prompt, owned URL schemes and
whether the owner takes over main-frame documents.

- **Storage profile:** cookies, storage and cache of a view, nested in
  the Kodi profile. HbbTV applications get one per broadcaster
  organisation (`hbbtv.<organisation id>`), web apps one per add-on,
  named by its add-on id. An HbbTV application that a web app covers
  runs in the web app's profile on the red button too.
  Where a platform has a single store, all views share it.
- **Placement:** *overlay*, above Kodi's playback and below Kodi's GUI
  (HbbTV), or *page*, the page of a player in place of a video (web
  apps). How a backend shows it is in [Picture](#picture).
- **Channel:** Kodi runs scripts in a view; the page sends requests
  through `window.prompt()` with a fixed message, the engine asks for
  main-frame documents and for resources of owned schemes. The owner
  answers each request; the answer goes back through the backend with
  the request's id, so that an engine in another process can answer
  later. Backends in Kodi's process are called directly. WPE WebKit
  runs in its own process and talks to Kodi over the `kodi_bridge_v1`
  Wayland protocol, which binds a view to its surface and carries the
  messages of a generic channel: JSON envelopes naming the operation,
  with each body in a sealed memfd.
- **Keys:** backends whose view gets keys first ask the key router;
  on Linux Kodi gets them first and asks the same router.
- **Text input:** a text field reports focus to the owner, Kodi shows
  its keyboard and the owner puts the text into the field by script.
  On Linux the client uses text-input-v3 for the same.
- **Media pause:** Kodi asks the engine to pause or resume the media
  of a view's page (`IWebBackend::SetViewMediaPaused()`), and learns
  from the answer whether the engine has that request at all. The
  request is advisory: its effect is observed only through the page's
  media state, as for a pause the page makes itself. CEC's pause on
  deactivation of the source asks it of a web app whose page plays,
  counts the page as paused by CEC once its media state shows a pause
  after the request, and asks for the resume on activation; an engine
  without the request leaves the page as it is. Implemented by: none
  yet.

| Feature | macOS | Android | Linux | Windows |
|---------|-------|---------|-------|---------|
| Engine | WKWebView, in Kodi's process | system WebView, in Kodi's process | WPE WebKit, own process | WebView2, own browser process |
| Placement | own window, GUI in top layer | own view, GUI in top layer | frames drawn by Kodi | composition visual, GUI in top layer |
| Page requests | prompt panel | `onJsPrompt` | `script-dialog` | `ScriptDialogOpening` |
| Documents | navigation response | `shouldInterceptRequest` | `decide-policy` | `WebResourceRequested` |
| Owned schemes | `WKURLSchemeHandler` | `shouldInterceptRequest`, at a scheme-relative URL | URI scheme, registered as secure | custom scheme, registered as secure |
| Storage profiles | per profile from macOS 14 | per profile where WebView offers it | per profile | per profile |
| Content filters | `WKContentRuleList` | `shouldInterceptRequest` | content filter store | `WebResourceRequested` |

### From channel switch to running application

```mermaid
sequenceDiagram
  participant A as PVR add-on
  participant V as VideoPlayer
  participant H as CPVRHbbTV
  participant E as Backend
  A->>V: AIT stream packets
  V->>H: OnSection(applications)
  H->>E: PrepareEngine() (warm up the engine)
  V->>H: OnAVStarted()
  Note over H: autostart enabled and signalled:<br>start it once audio and video are in sync
  H->>E: OpenView(overlay, polyfill), LoadUrl(url)
  E->>H: document request, answered by the bridge's fetch
  Note over A,E: channel switch closes the AIT stream
  V->>H: Clear()
  H->>E: CloseView()
```

Without autostart the user starts the application with the red key, as
on a TV set, from the OSD button, or from a key a user keymap binds to
`PVR.HbbTVLaunch()`.

A refresh rate switch at channel start completes before audio and video
are in sync, so an autostarted application never starts in the middle
of it. The display itself may still be locking on to the new mode at
that moment, and Kodi gets no event for when it has: on such a display
the first moments of the application can go unseen. This is a known
limitation.

### Keys

An application announces the key sets it wants (colours, navigation,
digits, playback). Kodi keeps every key the application did not ask
for, and all keys while Kodi itself shows something. The router is the
web view layer's; HbbTV's key policy decides as below.

```mermaid
flowchart TD
  K[Key press] --> W{Kodi shows a dialog,<br>OSD or other window?}
  W -- yes --> KODI[Kodi]
  W -- no --> M{Modifier pressed or<br>text input active?}
  M -- yes --> KODI
  M -- no --> H{Select held?}
  H -- yes --> DLG[Remote keys dialog]
  H -- no --> S{Key is in a key set<br>the application asked for?}
  S -- no --> KODI
  S -- yes --> L{Held, and Kodi maps<br>a long press of the key?}
  L -- no --> APP[Application]
  L -- yes --> LP[Kodi's long press action]
```

Escape is not an HbbTV key and always goes to Kodi. Only the exit
button of the remote keys dialog, `PVR.HbbTVClose` and a channel switch
end an application.

### Picture

On macOS and Android the web view is a platform window above Kodi's
window, so it would cover Kodi's GUI. With a view shown, the window
manager renders the GUI into an offscreen *top layer* instead, which the
platform shows above the web view. The video stays in Kodi's window
beneath.

On Linux the backend hands the view's pictures to Kodi, which draws an
overlay view between the video and the GUI, and a page view in place of
the video. No top layer is needed.

```mermaid
flowchart TB
  T[Top layer: Kodi GUI, dialogs, OSD] --- A[Web view: HbbTV application, transparent]
  A --- V[Kodi window: broadcast video, scaled if the application asks]
```

## Options and trade-offs

- **Embedded browser (CEF, offscreen):** one implementation for all
  desktop platforms, but large, and its builds lack H.264/AAC, which
  application videos need.
- **WPE WebKit everywhere:** Linux only.
- **Browser add-on:** cannot place a view between the video and the
  GUI or take part in key routing without the same core changes.
- **An engine interface for HbbTV alone:** a second one would follow
  for web apps, with the same platform code twice.
- **Own implementation of the HbbTV objects:** ORB is maintained by
  the industry and tested against real applications; fixes found with
  Kodi went upstream.
- **System web views, WPE WebKit on Linux (chosen):** no new binary
  dependency on macOS and Android, media codecs and DRM of the
  platform, small backends. Cost: one backend per platform and the top
  layer.

## Could it be isolated?

Partly. It is an optional feature behind a setting, and platforms plug
in behind `IWebBackend`. The signalling comes from PVR add-ons.
The backends need the platform's window and input handling, which
add-ons cannot reach, so they live in core.

## Merge plan

No intermediate breakage: until a backend lands, the settings stay
hidden and nothing runs.

| Wave | PR | Lines |
|------|----|-------|
| 1 Prerequisites, independent | PVR API: AIT stream type | 60 |
| | Web view layer | 870 |
| | Top layer for the GUI above platform windows | 260 |
| | Long press lookup and execution by keysym | 45 |
| | Restrict the full screen video rectangle | 25 |
| 2 PVR core | AIT parser | 290 |
| | HbbTV component, engine interface, settings | 520 |
| | VideoPlayer: AIT stream player | 280 |
| 3 Bridge | Build the ORB polyfill | 570 |
| | Bridge | 910 |
| | Key router | 250 |
| 4 User interface | Remote keys dialog, OSD button | 680 |
| 5 Backends | macOS | 990 |
| | Android | 1150 |

The polyfill PR is mostly the licence text and the patch.

## Proof of concept (optional)

Works on macOS and Android TV with German broadcasters' applications.
Draft PR with the complete series for test builds: #31473.

## History

- 2026-12-20: Initial proposal.
- 2026-12-21: Web view layer shared with web apps, backends per
  platform, Linux.
