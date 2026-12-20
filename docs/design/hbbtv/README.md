# HbbTV applications for live TV and radio

**Status:** Proposed

**Author:** ksooo
**Affected areas:** PVR, PVR add-on API, VideoPlayer, guilib, windowing,
input, Estuary, build system, macOS, Android
**Related PRs:** #31473 (proof of concept, not to be merged)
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
- **Build system:** builds the browser side from a pinned version of
  the [ORB](https://github.com/OpenRedButtonProject/Orb) polyfill
  (Apache-2.0), downloaded like other dependencies.
- **Platforms:** application engines for macOS (WKWebView) and Android
  (system WebView).

## What breaks

Nothing for existing users. The feature is off by default and its
settings are hidden on platforms without an engine.

- PVR add-on API 9.2.1 to 9.3.0: one new stream type, existing add-ons
  keep working.
- Skins: one new dialog (`DialogPVRRemoteKeys.xml`). Skins without it
  do not get the dialog and keep Kodi's handling of Select. An
  application then ends with a channel switch or `PVR.HbbTVClose`.
- Keymaps: in full screen live TV and radio the colour keys go to the
  application, and red starts one if the channel signals it. Without
  an application they keep their global actions.
- While an application runs, holding Select opens the remote keys
  dialog instead of Kodi's long press action for Select (the channel
  OSD in live TV). Without a running application nothing changes.
- Privacy: a running application talks to the broadcaster's servers.
  Starting applications automatically on channel switch is a second
  setting, also off by default.

## Open questions

1. Windows and Linux have no engine yet. Is shipping macOS and Android
   first acceptable?
2. The top layer needs OpenGL or OpenGL ES 3. Is leaving out ES 2
   devices acceptable?

## Proposal

### Building blocks

Kodi does not implement a browser. Each platform contributes an
*engine* that shows the application in the system's web view above the
video. Everything else is shared.

```mermaid
flowchart LR
  subgraph addon [PVR add-on]
    AIT[AIT stream]
  end
  subgraph core [Kodi core, shared]
    VP[VideoPlayer<br>AIT stream player]
    HBB[CPVRHbbTV<br>applications of the channel]
    BR[Bridge<br>JSON requests]
    KR[Key router]
    PVR[PVR manager]
    GUI[GUI in top layer]
  end
  subgraph platform [Platform]
    ENG[Engine<br>IPVRHbbTVEngine]
    WV[Web view<br>application + ORB polyfill]
  end
  AIT --> VP --> HBB
  HBB -- launch / close --> ENG --> WV
  WV -- request --> BR --> PVR
  ENG -- key --> KR
  KR -- application --> WV
  KR -- Kodi --> GUI
```

- **`CPVRHbbTV`** (PVR component) knows the applications signalled for
  the playing channel and owns the engine. It forgets them, and closes
  a running application, when the AIT stream closes.
- **`IPVRHbbTVEngine`** is the only interface a platform implements:
  prepare, launch, close, load URL, show/hide, run script, send key.
- **ORB polyfill** provides the HbbTV/OIPF JavaScript objects inside
  the application document and turns their calls into JSON requests.
- **Bridge** answers those requests. Channel, channel list, components,
  video rectangle, volume, key set, text input and application
  lifecycle map onto Kodi; the rest gets a static default answer.
- **Key router** decides per key press between application and Kodi.

### From channel switch to running application

```mermaid
sequenceDiagram
  participant A as PVR add-on
  participant V as VideoPlayer
  participant H as CPVRHbbTV
  participant E as Engine
  A->>V: AIT stream packets
  V->>H: OnSection(applications)
  H->>E: Prepare() (warm up the web view)
  V->>H: OnAVStarted()
  Note over H: autostart enabled and signalled:<br>wait 5 s for playback to settle
  H->>E: Launch(url)
  E->>E: fetch document, inject polyfill
  Note over A,E: channel switch closes the AIT stream
  V->>H: Clear()
  H->>E: Close()
```

Without autostart the user starts the application from the OSD button
or a key (`PVR.HbbTVLaunch`).

### Keys

An application announces the key sets it wants (colours, navigation,
digits, playback). Kodi keeps every key the application did not ask
for, and all keys while Kodi itself shows something.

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

The web view is a platform window above Kodi's window, so it would
cover Kodi's GUI. With an engine active, the window manager renders the
GUI into an offscreen *top layer* instead, which the platform shows
above the web view. The video stays in Kodi's window beneath.

```mermaid
flowchart TB
  T[Top layer: Kodi GUI, dialogs, OSD] --- A[Web view: HbbTV application, transparent]
  A --- V[Kodi window: broadcast video, scaled if the application asks]
```

## Options and trade-offs

- **Embedded browser (CEF, offscreen):** one implementation for all
  desktop platforms, but large, and its builds lack H.264/AAC, which
  application videos need.
- **WPE WebKit:** Linux only.
- **Browser add-on:** cannot place a view between the video and the
  GUI or take part in key routing without the same core changes.
- **Own implementation of the HbbTV objects:** ORB is maintained by
  the industry and tested against real applications; fixes found with
  Kodi went upstream.
- **System web views (chosen):** no new binary dependency, media
  codecs and DRM of the platform, small engines. Cost: one engine per
  platform and the top layer.

## Could it be isolated?

Partly. It is an optional feature behind a setting, and platforms plug
in behind `IPVRHbbTVEngine`. The signalling comes from PVR add-ons.
The engines need the platform's window and input handling, which
add-ons cannot reach, so they live in core.

## Merge plan

No intermediate breakage: until an engine lands, the settings stay
hidden and nothing runs.

| Wave | PR | Lines |
|------|----|-------|
| 1 Prerequisites, independent | PVR API: AIT stream type | 60 |
| | Top layer for the GUI above platform windows | 260 |
| | Long press lookup and execution by keysym | 45 |
| | Restrict the full screen video rectangle | 25 |
| 2 PVR core | AIT parser | 290 |
| | HbbTV component, engine interface, settings | 520 |
| | VideoPlayer: AIT stream player | 280 |
| 3 Bridge | Build the ORB polyfill | 570 |
| | Bridge | 910 |
| | Key router | 250 |
| 4 User interface | Remote keys dialog, colour keys, OSD button | 680 |
| 5 Engines | macOS | 990 |
| | Android | 1150 |

The polyfill PR is mostly the licence text and the patch.

## Proof of concept (optional)

Works on macOS and Android TV with German broadcasters' applications.
Draft PR with the complete series for test builds: #31473.

## History

- 2026-12-20: Initial proposal.
