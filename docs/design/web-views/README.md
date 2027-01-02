# Web view framework

**Status:** Proposed

**Author:** dangowrt
**Affected areas:** web, windowing, guilib, rendering, VideoPlayer,
AudioEngine, input, settings, dialogs, add-ons, filesystem, JSON-RPC,
UPnP, CEC, Estuary, build system, Linux
**Related PRs:** #30315 (web apps through a hosted Wayland client),
#31472, #31734
**Forum thread:** none yet

## Summary

Give Kodi a way to render HTML web content, suitable for typical for-TV
applications, using the platform's system web view renderer by default.

This would facilitate the cross-platform implementation of features like
HbbTV, bring the for-TV web to Kodi's users, and potentially open a new
add-on bazaar for entry points and user modifications to for-TV portals.
Existing users gain web pages and, on GBM, a new possible display-plane
assignment; the exact platform scope, web-app packaging and ownership of
some shared layers remain open questions for the team.

## Why

The for-TV web spans several ecosystems. Broadcaster-signalled systems
such as HbbTV, ATSC 3.0, Hybridcast and Ginga combine linear broadcast
with broadband applications. Operator platforms such as YouView/Freely,
Comcast X1/RDK and TiVo combine live television, radio, catch-up and
on-demand services. Manufacturer platforms such as Samsung Tizen TV and
LG webOS TV host HTML applications, including public services such as BBC
iPlayer, live radio and programme information. These are different
ecosystems, but their pages commonly need HTML5 audio and video,
JavaScript, MSE/EME, WebAssembly and DRM.

Their engines range from WebKit to Chromium and vary by platform and
generation. Each app is built by its publisher alone, for the TV
platforms it picks, and its users have had little say in how it runs.
And unlike on desktop browsers, "big-screen" platforms commonly lack any
way for users to install ad-blockers or avoid tracking.

The renderer is only the common foundation. Broadcast signalling,
application lifecycle, receiver APIs, remote input, media integration,
accessibility and licensed DRM belong to the surrounding ecosystem and
are not supplied by an HTML renderer alone. This design therefore keeps
the web view layer general while features such as web apps and HbbTV
provide their own integration.

And Kodi seems to be the ideal place to allow users to access the
fragmented and un-searchable for-TV web applications ;)

## What it touches

- **web (new, `xbmc/web`):** backend interface, view manager, key
  router, message channel, content filter lists, page reports, the
  views of web apps, the backend of an engine in a separate program,
  and a transport for each window system.
- **windowing, guilib, rendering:** per window system, a layer for the
  page between Kodi's video and its GUI (*page layer*) and, where the
  platform draws the page itself, a layer for Kodi's GUI above the page
  (*top layer*); where the display hardware supports it, an assignment
  of the display's hardware planes.
- **platform:** the host, transport and page-layer integration required
  by each supported window system.
- **VideoPlayer:** Kodi's view mode settings for a picture placed outside
  the player, such as a page; showing the DRM PRIME buffers an engine
  hands over.
- **cores, add-ons, input:** a web player (`CWebPlayer`); the add-on
  types `kodi.webapp`, `kodi.webapp.module` and `kodi.webengine`; long
  presses looked up by key, input handlers that see keys and touch
  before Kodi turns them into actions or gestures, and actions marked
  with whether a user's input raised them.
- **AudioEngine:** the frame of an IEC 61937 burst unpacked; a page's
  audio played as streams of Kodi's audio engine.
- **settings, dialogs, filesystem:** settings that run a built-in
  command; a keyboard dialog in a window of its own; the web settings;
  web apps listed in the add-ons directory (`addons://sources/webapp`).
- **interfaces, Estuary:** JSON-RPC, the UPnP renderer and CEC treat a
  page that plays media as playback; Home lists web apps.
- **Build system:** the optional Wayland server libraries
  (`ENABLE_WAYLANDSERVER`).
- **Notified:** ksooo; the code owners of GBM, rendering, VideoPlayer,
  AudioEngine, Linux, Wayland, input, peripherals, filesystem, UPnP and
  Estuary.

## What breaks

Where a build has no backend, or its window system cannot show what the
backend produces, no page opens and Home shows no web apps.

- **Default:** the setting "Show web pages" (`web.enabled`) is on by
  default where Kodi has a backend and page layer for the window system.
  Where it is unavailable, the setting is hidden or disabled and no page
  opens. A change takes effect at Kodi's next start. The setting "Web
  engine" (`web.engine`) chooses the engine among the installed add-ons
  of the type `kodi.webengine`; with no usable engine installed no page
  opens.
- **GBM display planes:** on GBM, where Kodi drives the display itself,
  Kodi assigns the display's hardware planes when it creates its window,
  for every user, also without web views. The assignment follows two
  settings, the PRIME decoder and the render method. With the default
  render method "EGL", Kodi uses one plane, for its GUI: the first plane
  that can show the GUI's framebuffer. With the PRIME decoder and
  "Direct To Plane", Kodi uses a plane for video, one above it for the
  GUI and, where the hardware has a plane between those two, a third
  for pages; video shown directly on a plane then takes only the video
  plane's formats. OpenGL output in a format the GUI plane lacks, such
  as 10-bit, moves to a plane that has it while no video is on the
  video plane, and Kodi puts the planes' stacking order (`zpos`) back
  as it found it when it exits; see the
  [Linux notes](https://github.com/dangowrt/xbmc/blob/kodi-web-views/docs/web-views/README.Linux.md#121-display-planes-on-gbm).
- **Home:** Estuary shows a "Web apps" item where Kodi can run web apps
  (`System.SupportsWebApps`) where a backend and page layer are
  available, "Show web pages" was on when Kodi started and a web engine
  is installed. A skin setting hides it. Kodi ships no web app.
- **Skins, keymaps, JSON-RPC:** new windows `WebFullScreen.xml`,
  `DialogWebOSD.xml` and `DialogWebKeyboard.xml`, which Estuary
  provides; the web OSD gives the page's title and URL as its window
  properties `WebTitle` and `WebUrl`, shown as they are; new infobools
  `System.SupportsWeb...`, `Player.HasWebView` and `Player.HasWebVideo`;
  new keymap sections only; in JSON-RPC 14.3.0,
  `Player.GetActivePlayers` may report the player type (`playertype`)
  `web`, `Player.OnPause`, `Player.OnResume` and `Player.OnAVChange`
  also come for a page's media, and `Player.PlayPause` hands the page
  its play/pause key. A skin without `DialogWebOSD.xml` still shows the
  page, but has no back, forward, reload or close controls for it.
- **Add-ons:** Kodi keeps an element of an add-on's extension that has
  no text, attributes or children as an entry without values, for every
  add-on type. A web app's art may be an https
  URL. The framework leaves the binary add-on APIs unchanged.
- **User data:** where the backend offers storage profiles, a web app
  keeps its cookies, storage and cache in a profile of its own, separate
  per Kodi profile; uninstalling the app with its data removes it for
  the Kodi profile in use. Without storage profiles, views use the
  backend's shared store and Kodi cannot promise per-app isolation or
  removal on uninstall. Kodi downloads the shared content filter lists
  that enabled web apps ask for, from the addresses in
  `system/contentfilterlists.xml`, which `advancedsettings.xml` can
  extend or override.
- **Prerequisites** state their effects in their own pull requests.

## Open questions

### First, two questions about the whole

1. Is a web app as this design shapes it, a bookmark of a site with the
   engine settings, user scripts and content filters the site needs, an
   add-on type Kodi wants? Web apps could also be described in lists
   kept outside Kodi's add-on repositories, as M3U playlists can be
   for PVR IPTV Simple Client. How Kodi shapes its add-on ecosystem is
   an architectural question for the Kodi team to decide.
2. How should Kodi's Python add-ons reach a web engine and work with it?
   An add-on can run a web app with a URL (`RunAddon`): one of the
   app's start pages, or a URL under one the app declares in `handles`.
   That serves a site of the for-TV web, such as a streaming service's
   TV app. It leaves out an add-on that signs in to its service in a
   page, associates a device with an account, shows a page of its own,
   or has Kodi open a URL in whichever web app handles it. Some services
   refuse a sign-in in an embedded view, and their terms tie credentials
   to one client. Such an add-on could sign in through a view of Kodi's,
   with a device code shown in Kodi's GUI, in the system browser, or
   through a web app's own sign-in. This design proposes no answer; the
   question is for discussion.

### Engine contract

3. An engine comes as an add-on of a new type, `kodi.webengine`, which
   the setting "Web engine" (`web.engine`) chooses, as the screensaver
   setting chooses a screensaver; a platform's own web view comes as a
   built-in placeholder add-on of that type, which names no program. Is
   an add-on type the way Kodi wants engines to be installed and chosen?
4. The WPE WebKit client lives in a repository of its own. It relies on
   WPE WebKit changes that release 2.54 lacks: a page's video on Kodi's
   video plane, a Widevine CDM that Kodi installed, the key values of a
   remote's OK, Select, digit, Play/Pause, channel and info keys, and
   the text Kodi's keyboard types into a page's field. Where should such
   clients, and the engine changes they rely on, live: in Kodi's tree,
   under the xbmc organisation, or outside?

### Display and planes

5. On GBM with "Direct To Plane", Kodi keeps a display plane for pages
   for every user, also where no web view backend runs. Should it keep
   one only where a backend runs?
6. Which window systems should provide a page layer first, and what
   should Kodi show when a backend or page layer is unavailable?

### Views

7. Each part of Kodi that shows pages, such as the web app player, holds
   one page, and Kodi shows one page at a time. Should a part hold more
   than one page, or Kodi show two at once?

### Media

8. A page's video is either drawn by the engine into the page or handed
   by the engine to Kodi's video layer beneath the page. The interface
   reserves a third way, which no backend offers yet: Kodi's own player
   plays the media the page names (`WebMediaPath::KODI_PLAYER`). Should
   it stay reserved?

## Proposal

### Building blocks

A browser engine draws the pages. A *backend* (`IWebBackend`) drives one
engine. A *feature* (`IWebViewOwner`) is a part of Kodi that shows
pages, such as web apps; it owns each *view*, one page, that it opens.
The web view manager (`CWebViewManager`), an application component,
holds the build's backend and hands each view's events to the feature
that owns it. Web apps are one feature, played by the web player; HbbTV
is another. Backends are of two kinds. A backend in Kodi's process calls
an engine's API directly. On a platform where an app may start no
programs, an engine linked into Kodi would need one. The backend of an
engine program
(`CWebBackendProcess`) runs any engine as a separate program that speaks
the engine contract, the same on every platform with a transport for the
program's pictures and input. Engines built for several platforms, such
as CEF, Cobalt or Servo, come this way, as programs. An engine
comes as an add-on of the type `kodi.webengine`, which the setting "Web
engine" (`web.engine`) chooses, as the screensaver setting chooses a
screensaver. An add-on that names a program for the platform runs as
such a program. A platform's own web view can be exposed through a
built-in placeholder add-on, which names no program. With it chosen,
Kodi's backend for that web view shows the pages; where it is the only
engine add-on, the setting defaults to it. `CreateWebBackend()` makes
the backend of the chosen add-on, one at a time. What every engine
meets, and what an engine program speaks, is the engine contract, the
other half of this design, in its own section below.

```mermaid
flowchart LR
  WP[CWebPlayer<br>web apps] --> WVM[CWebViewManager<br>views and owners]
  F[Other features] --> WVM
  WP --> KR[CWebKeyRouter<br>policy per feature]
  F --> KR
  WVM --> BE[IWebBackend]
  subgraph inproc [Backends in Kodi's process]
    PB[Platform web views]
    LB[An engine linked into Kodi<br>where no program may run]
  end
  BE --> PB
  BE -.-> LB
  BE --> PR[CWebBackendProcess<br>any engine as a program]
  PR <-- engine contract --> EP[Engine programs<br>WPE WebKit; CEF, Cobalt, Servo in principle]
  PR --> WL[Transport per platform]
  WL -- page buffers --> GBM[GBM page layer<br>a display plane of its own, or drawn by Kodi]
  WL -- page buffers --> WAY[Wayland page layer<br>drawn by Kodi]
  WL -.-> X11[X11 page layer]
```

### Views

A *view* is one page, numbered by Kodi and opened by the feature that
owns it. Its setup (`WebViewSetup`) applies before the first page
loads: storage profile, user agent, viewport, scripts that run before
the page's own, content filters, whether encrypted media and software
video decoding are allowed, the URL schemes whose requests the feature
answers, and the *marker*, the message by which the page sends requests
to the feature (see Requests from a page), among others. The web view
manager adds scripts of its own: in every frame, one that reports the
focused text field; in the main frame, one that finds the DRM key
systems the page can use, unless the backend knows the platform's; and,
where encrypted media is not allowed, one that removes its API from
every frame. One view is shown at a time.

Where the backend offers storage profiles, a *storage profile* holds the
cookies, storage and cache of views, and is separate per Kodi profile:
its files lie in the Kodi profile, or,
where an engine keeps them elsewhere, they are named by a key made of
the Kodi profile's path and the storage profile's name
(`StorageProfileKey()`). Kodi starts the backend when a Kodi profile
loads and stops it at log off, so no engine runs on the login screen.
Clearing a storage profile waits until its views are closed and holds
new views until it is done. Kodi records the clear in the Kodi profile
until then, so that a clear cut short by Kodi's exit completes at the
next start.

### Backend interface

`IWebBackend` is the one interface a backend implements;
`CreateWebBackend()` makes the build's. It opens, shows, navigates and
closes views, runs scripts, sends keys and text, answers requests,
clears storage profiles, prepares content filter lists, hands over the
Widevine CDM Kodi installed and lets a page's video use Kodi's video
layer. The backend reports events to Kodi on its own threads and may
wait there for Kodi's answer. A backend states what it produces for a
page, a native view of the platform or buffers, and what it offers
(`WebCapability`): storage profiles, pointer and touch input through
Kodi, the platform's DRM key systems, a CDM from Kodi, page video on
Kodi's video layer, software video decoding as a choice per view, page
audio through AudioEngine, text entry in any frame. The interface also
has a request to pause a page's media (`SetViewMediaPaused()`), which a
backend may ignore; none acts on it yet.

### Picture

The window system's *page layer* (`IPageLayer`) shows what the backend
produces. It lies between Kodi's video and its GUI while a window that
shows media full screen is active: full screen video, the visualisation
or the web player's window. Where the window system has a page plane it
also lies behind Kodi's other windows where the skin has a visible video
window; elsewhere only the page's sound continues while those windows
are shown. Every frame, the web view manager moves it
to where the feature places the page; a web app's page takes the place
of a video. Where the platform draws the page itself, as a native view
above Kodi's window, Kodi draws its GUI, all but the full screen
window, into a *top layer* above the page. On GBM, Kodi shows the
page's buffers on a display plane of their own where the display has
one between the video and the GUI planes, or draws them itself above the
video and below the dialogs. These page layers are provided by the
window-system integrations that support them.

Kodi's view settings, such as zoom and stretch, place a page as they
place a video: as a picture of the page's viewport size, or of the
screen's (`CWebPageGeometry`). Pointer and touch positions map back onto
the page the same way. Where the backend and the window system support
it, a page's video shows on Kodi's video layer beneath the page. The web
player's view keeps that layer as long as the web player makes it
available, shown or not; any other view keeps it only while shown. The
video fills the rectangle the page reports for it, scaled with the page,
or else the whole page at its aspect ratio, and for the web player's
view Kodi's stream information then describes it.

### Display planes on GBM

Whenever Kodi creates its window, at start, when the GUI's resolution
changes and when the PRIME decoder or render method setting changes,
Kodi on GBM decides what each hardware plane of the display controller
(crtc) shows. With the PRIME decoder and "Direct To Plane", Kodi chooses
a plane for video, one above it for the GUI and, where a plane lies
between the two, one for pages; otherwise it uses one plane, for the
GUI. Before it uses the planes, Kodi has the kernel test the assignment
with a picture on the video plane (an atomic test commit), and, where
that test fails, without a picture on the video plane. Only where both
tests fail is there no page plane. The assignment stays while the window
exists, and a
change of either setting waits until no video shows and no page is on a
plane. Where OpenGL output needs a format the GUI plane lacks, such as
10-bit on the UI layers of Allwinner's display engines, the output
moves to the first plane of the crtc that takes it while no video is on
the video plane, and returns to the GUI plane at 8 bits. Kodi records
the planes' `zpos` when it sets the display up and restores it when it
exits. The
[Linux notes](https://github.com/dangowrt/xbmc/blob/kodi-web-views/docs/web-views/README.Linux.md#121-display-planes-on-gbm)
give the rules by which the planes are chosen.

### Requests from a page

A page sends a request to the feature that owns its view by calling
`window.prompt()` with the view's marker. Each request has a number, so
that Kodi can answer it after its handler has returned while the page's
`window.prompt()` waits, also when the engine runs in another process.
The engine asks the feature with numbered requests of its own for the
main-frame documents the feature supplies itself, where the view's
setup asks for them, and for resources of the URL schemes it serves. A
view whose feature takes no requests, such as a web app's, gets the web
view manager's marker, which
carries only the manager's own reports. The report of the key systems a
page can use carries a random secret Kodi makes for the view
(`RandomToken()`). The web player logs a page's address without
credentials, query, fragment or inline data, and the report of a text
field never holds the text of a password field.

### Keys

While a view is shown, Kodi's key router (`CWebKeyRouter`) decides for
every key, but a press that wakes Kodi's screensaver or display, whether
the page or Kodi gets it, by the rules of the view's feature
(`IWebKeyPolicy`), in this order:

1. Repeats and release go where the press went, whatever modifiers
   they carry; after a long press, to no one.
2. The feature says Kodi takes keys, as while Kodi shows a dialog that
   takes input above the page: Kodi.
3. A text field of the page has the focus: the page gets the keys of
   text entry, characters with no modifier but Shift or AltGr, those
   two keys, Backspace and Delete (ETSI TS 102 796 V1.7.1 clause
   10.2.2.1).
4. A key pressed with a modifier: Kodi.
5. The feature may hold the press back: held longer than the long press
   time, it is the feature's long press; released earlier, it goes on
   to the next rule.
6. The feature says the page wants the key: the page, to which the
   feature may deliver it in its own way. Otherwise: Kodi.

Where Kodi gets keys before the engine, the router decides before Kodi's
keymaps; where the platform's view gets them first, the view asks the
router. Some inputs reach
Kodi as actions, already mapped by a keymap: CEC, LIRC, the event server
and JSON-RPC `Input.*`; the play and pause of JSON-RPC
`Player.PlayPause` and of a UPnP control point come the same way, as
the remote's play/pause key. Kodi turns such an action back into the
remote key it stands for (`WebRemoteKeyFor()`), routes it by rules 2
and 6, and sends it to the page as a press and release (`SendKey()`), through the
platform input transport. An
action Kodi raises itself stands for no key. Of the keys that reach
rule 6, a web app's page gets every key except those bound in the
`FullscreenWeb` keymap section and,
among keys that type no character, those bound to a built-in command,
the volume or mute; the colour keys go to the page whatever they are
bound to. The feature also says where on the screen its page takes
pointer and touch input, and whether its page takes the keys
(`OnViewTakesKeys()`), which the backend follows with the page's
keyboard focus (`SetViewTakesKeys()`): the web player's page has it in
its full screen window and while Kodi's keyboard types into one of its
fields. Input the page takes counts as user activity for Kodi's idle
timers.

### Web apps

A web app is an add-on of the type `kodi.webapp`
(`addons/kodi.webapp/webapp.xsd`). Its `addon.xml` names start URLs,
the URLs it handles beyond its start pages (`handles`, from
`kodi.webapp` 2.1.0), user agents, user scripts, content filters, the
viewport its pages are written for, and whether encrypted media is
optional for it. Scripts
and filters may come from an add-on of the type `kodi.webapp.module`
that the app depends on. Kodi adds the per-app settings of
`system/settings/webapp.xml` that apply. The app's view is set up from
its `addon.xml` and settings (`WebAppViewSetup()`), with a storage
profile named by the add-on id. Running the add-on (`RunAddon`) plays
its start URL in the web player, or a URL given with it where that URL
is one of the app's start pages or lies under a URL it handles, or
returns to the app where it already plays. Kodi loads such a URL as
given; the app's own user script maps it to the app's page.

### Web player

The web player (`CWebPlayer`) is one of Kodi's players. It shows its
view while its full screen window is active; where [Picture](#picture)
says so, it also shows behind Kodi's other windows; its on-screen
display goes back, forward, reloads and closes. Before it opens the view
of an app
that gets encrypted media and imports inputstreamhelper while no
Widevine CDM is installed, it starts the engine and, where the engine
takes its CDM from Kodi, lets inputstreamhelper offer to install one;
the app opens whatever the user decides. It then waits, with a progress
dialog the user can cancel, for the app's shared content filter lists,
and does not open without them. While the page plays media, shown or
not, Kodi's screensaver, the display's power-off, JSON-RPC, the UPnP
renderer and CEC standby treat it as they treat Kodi's own playback; the
idle shutdown waits as long as the web player runs. OK on a text field, or a tap or click on it, opens Kodi's on-screen
keyboard where the window-system integration requires Kodi to provide
one.

### Use by other add-ons

Other add-ons, Python and C++, may need a web page or a sign-in: a
video add-on that signs in to its service, a service's web app that
onboards a device, a cloud-drive VFS add-on. An add-on can run a web
app on one of its own pages or a URL it handles (`RunAddon`). The
intended use of `handles` is routing: Kodi opening a URL, from JSON-RPC
`Player.Open`, another add-on or a share path, in the web app that
handles it, with a rule for two apps that handle the same URL. How
other add-ons sign in is open question 2: some services refuse a
sign-in in an embedded view, and their terms tie credentials to one
client.

### Media, DRM and content filters

A page's video reaches the screen on one of three paths
(`WebMediaPath`): A, the engine draws it into the page; B, the engine
hands its frames to Kodi's video layer beneath the page; C, Kodi's own
player plays the media the page names, reserved and offered by no
backend. The DRM
module (CDM) is the engine's own, or the Widevine CDM Kodi installed,
handed to an engine that takes it. Unless the backend names the
platform's key systems, a script in every main-frame document asks,
before the page's own scripts run, which DRM key systems the page can
use; a view without encrypted media gets none. A web app gets encrypted
media unless its `addon.xml`
says encrypted media is optional for it and the user has not allowed
it.

Shared content filter lists are Adblock Plus filter lists that web apps
ask for by name. Kodi downloads the lists of enabled web apps, checks
each with its server again when it expires, or, for a list that states
no expiry, when a view that uses it opens, downloads it again where it
changed, and converts it into content rules (see Engine contract). An
engine that takes them applies them; for the others, Kodi's own matcher
decides each load (`CContentFilterViews`).

### Platforms

Kodi shows pages where a backend runs and the window system has a page
layer for what the backend produces. An engine program runs where a
transport exists. This section is the platform status table. It
deliberately starts with the two Linux window-system combinations
covered by this proposal; adding another platform means adding or
updating its row here, rather than changing the general design below.

| Platform | Status quo | Intended path | Remaining work |
|---|---|---|---|
| Linux, GBM, OpenGL ES | engine program over the Wayland transport; page on a display plane of its own or drawn by Kodi; page video can use Kodi's video plane | complete the engine add-on and keep the page/video paths behind the common backend | engine add-on packaging and integration |
| Linux, Wayland, OpenGL ES | engine program over the Wayland transport; page drawn by Kodi; page video drawn by the engine | expose page video through Kodi's video layer | page-video transport and integration |

### Known limitations

The [Linux notes](https://github.com/dangowrt/xbmc/blob/kodi-web-views/docs/web-views/README.Linux.md)
record the detailed implementation evidence and limitations for these
two rows. The engine contract lists limits that apply independently of
the platform status table.

## Engine contract

The engine contract is what an engine implements to show Kodi's web
views, and what Kodi gives it in return. It is the other half of this
design, beside the framework inside Kodi. It has one form for every
engine: `IWebBackend`, which Kodi calls, and `IWebBackendObserver`,
through which a backend reports to Kodi. A platform's web view meets
it inside Kodi, in a backend that calls the platform's API. An engine
program meets it outside Kodi: the backend of an engine program
(`CWebBackendProcess`) turns each call into a message on the *channel*,
and the program speaks the channel, a *transport* for its pictures and
input, and the *sockets* for audio and video.
The
[notes on the engine contract](https://github.com/dangowrt/xbmc/blob/kodi-web-views/docs/web-views/README.Engine.md)
describe it in full.

Kodi holds what every engine uses alike: views and their setup, requests
from a page, content rules and their matching, the DOM key each remote
key stands for, and the sockets. The engine holds what belongs to it:
how it applies a view's setup, the product token Kodi puts in user
agents, and how it turns input into a page's events. The transport holds
what belongs to the platform. The first engine program uses WPE WebKit
and is built and installed separately from Kodi; a program of another
engine, such as Chromium or Servo, implements the same contract.

An engine program meets the contract through five connections, each
between one part of Kodi and the part of the program that speaks it.
The channel is the same on every platform; the program start, the
transport and the sockets described here are Linux's:

```mermaid
flowchart LR
  subgraph kodi [Kodi]
    BE[IWebBackend<br>and its observer]
    PROC[CWebBackendProcess]
    CH[CWebChannel<br>every platform]
    TR[CWebEngineTransportWayland<br>Linux]
    PROG[Program start<br>Linux]
    HOST[CWaylandHost<br>Linux]
    AUD[CWebAudioServer<br>Linux]
    VID[CWebVideoServer<br>GBM]
  end
  subgraph program [Engine program]
    MAIN[Process]
    ECH[Channel]
    EWL[Wayland client]
    AS[Audio sink]
    VS[Video sink]
  end
  BE --> PROC
  PROC --> CH
  PROC --> TR
  TR --> PROG
  TR --> HOST
  TR --> AUD
  TR --> VID
  PROG -- exec, environment --> MAIN
  CH <-- channel frames --> ECH
  HOST <-- views, buffers, input --> EWL
  AUD <-- kodi-web-audio --> AS
  VID <-- kodi-web-video --> VS
```

A platform's web view meets the same contract inside Kodi, with no
program, channel or sockets: its backend calls the platform's API. An
engine program uses the platform's transport and page layer:

```mermaid
flowchart LR
  subgraph kodi [Kodi]
    BE[IWebBackend<br>and its observer]
    LAYER[Platform page layer]
    W32[Platform web-view backend]
    PROC[CWebBackendProcess]
  end
  subgraph native [Platform web view]
    ENV[Environment]
    CTRL[View controller<br>one per view]
    CORE[Platform web-view API]
  end
  BE --> W32
  BE -.-> PROC
  W32 -- options, lifecycle --> ENV
  W32 -- bounds, profile, input --> CTRL
  LAYER -- page placement --> CTRL
  W32 <-- navigation, scripts, keys, requests --> CORE
```

### Overview

Each row is a group of the contract's items: the calls of Kodi's
interface, the messages and protocols an engine program speaks for them,
and the corresponding operations of a platform web-view API.

| Group | `IWebBackend` and observer | Engine program | Platform web view |
|---|---|---|---|
| Engine life | `Start()`, `Stop()`, `PrepareEngine()`, `StopEngine()`, `OnEngineAbilities()`, `GetEngineProduct()` | program start; `engine.abilities`, then `engine.ready`; graceful stop and the exit status | platform environment and lifecycle callbacks |
| Views | `OpenView()`, `CloseView()`, `SetViewVisible()`, `SetViewPageRect()`; `OnViewCreated()`, `OnViewUnavailable()`, `OnViewClosed()`, `OnViewExit()` | `view.open`, `view.close`, `view.show`, `view.hide`; `view.created`, `view.unavailable`, `view.closed`, `view.exit` | platform view and controller objects |
| Navigation | `LoadUrl()`, `Navigate()`; `OnViewNewDocument()`, `OnViewUrl()`, `OnViewTitle()`, `OnViewHistory()` | `navigation.load`, `.back`, `.forward`, `.reload`; `navigation.document`, `.url`, `.title`, `.state` | platform navigation and history callbacks |
| Scripts and page requests | setup's scripts, `RunScript()`; `OnViewPageRequest()`, `OnViewDocumentRequest()`, `OnViewResourceRequest()` and their answers | setup members; `channel.script`; `channel.page`, `channel.document`, `channel.resource` | platform script, dialog and resource-request APIs |
| Input | `SendKey()`, `EnterText()`, `SetViewPointerArea()`, `SetViewTakesKeys()`; `OnViewKey()`, `OnViewKeyHeld()`, `OnViewInput()` | platform input transport; `input.key`, `input.held` reserved | platform keyboard, pointer and touch APIs |
| Media | `OnViewMediaState()`, `SetViewVideoLayer()`, `SetCdmDirectory()`, `GetPlatformKeySystems()` | `media.state`; `kodi-web-audio`; `kodi-web-video` with `view.video`; `KODI_WEB_CDM_DIR` | platform media, DRM and message APIs |
| Storage | the setup's storage profile, `ClearStorage()`; `OnStorageCleared()` | setup member; `profile.clear`, `profile.cleared` | platform profile and data-store APIs |
| Content filters | the setup's filters, `SetContentFilterList()`; `OnContentFilterListPrepared()`, `OnContentFilterListCompiling()`, `OnViewContentCheck()` | setup member; `filter.list`, `filter.remove`; `filter.prepared`, `filter.progress`; `filter.check` reserved | platform content-rule or resource-request APIs |
| Pictures | `GetPageSource()` and the page layer | platform buffer transport, paced by frame callbacks | platform page and top-layer APIs |

Through the sockets and the CDM hand-over, only an engine program gives
Kodi a page's audio and video and takes the Widevine CDM Kodi
installed; a platform's web view plays them itself.

### The program

- **Add-on:** an engine is an add-on of the type `kodi.webengine`. Its
  `addon.xml` names the engine's program as the add-on's entry point for
  each platform it serves (`library_linux`, `library_windx`,
  `library_osx`), as Kodi's convention for entry points allows. It is no
  shared library: Kodi starts it as a program, from Kodi's directory of
  binary add-ons. The add-on imports `kodi.webengine.bridge` at the
  version of the channel it speaks. A program runs where a transport
  exists and the window system has a page layer for its buffers.
- **Start:** Kodi starts the program without arguments, with the first
  view or the first clear of a storage profile, or earlier where a
  feature asks for it (`PrepareEngine()`) and the setting "Start the web
  client ahead of use" is on. All views share one program. When a view
  opens with none open and the running program's files were replaced
  since it started, as by an update of the engine add-on, Kodi ends it,
  and the view opens in the new one.
- **Environment:** the program inherits Kodi's environment and gets the
  channel's connection on the descriptor named by `KODI_WEB_CHANNEL`;
  the four directories it keeps its files in, data, configuration and
  state in the Kodi profile and the cache in Kodi's temporary directory,
  each per Kodi profile; the path of the audio socket
  (`KODI_WEB_AUDIO_SOCKET`); the path of the video socket where Kodi
  shows page video on a plane (`KODI_WEB_VIDEO_SOCKET`); and the
  Widevine CDM's directory once one is installed (`KODI_WEB_CDM_DIR`).
  The platform transport adds its own connection and environment
  requirements.
- **Stop:** Kodi first sends the graceful `engine.stop` event over the
  control channel. The engine closes its views, releases its resources
  and exits with status 0. A backend may use its platform process
  control mechanism to request the same graceful exit when the channel
  is unavailable. Kodi uses forced termination only when the graceful
  request cannot complete, and makes no cleanup guarantee after that.
  Kodi closes its end of the channel
  after it has reaped the program. The program exits with a failure
  status when it cannot start or loses Kodi; Kodi logs the status and
  acts the same for every value. When the program exits, its views close,
  and the next request starts it again, unless the transport itself
  stopped; views are then unavailable until Kodi starts the backend
  again.

### The channel

- **Connection:** a connection of its own per program, defined by the
  transport used by the backend.
- **Frames:** one frame per message, of unsigned 32-bit little-endian
  integers and bytes: the envelope's length, the number of bodies, each
  body's length, the envelope, then the bodies. A receiver grows its
  buffer as bytes arrive, never ahead of them, up to a maximum frame
  size; both directions use the same `MAX_ENGINE_FRAME_BYTES` limit,
  currently 1279353 bytes, which is the largest Kodi-generated
  `channel.document` frame within its bounds. Kodi applies the same
  limit to frames sent to the engine, and an engine must accept every
  conforming frame up to that size. A frame past the
  maximum, which Kodi refuses as its header arrives, a frame that cannot
  be held, an envelope that is not valid, a body index out of range or a
  connection that ends inside a frame ends the connection.
- **Envelope:** JSON with the channel version (`v`), the kind (`k`: an
  event `ev`, a request `req` or its reply `rep`), a request's number
  (`id`), the operation (`op`) and its members (`b`), where a member
  that carries bytes names a body by its index. The direct members of
  `b` are scalars or body references. `view.open` is the documented
  exception: its `setup` member is a nested JSON object. Its string,
  integer and boolean fields remain JSON scalars; `loadHeaders` is an
  array of two-string arrays; `documentStartScripts` is an array of
  objects with a body index named `source` and a boolean `allFrames`;
  `contentFilters` is an array of objects with a string `name` and a
  body index named `rules`; `contentFilterLists` and `ownedSchemes` are
  arrays of strings. The remaining setup fields are scalar values,
  including `storageProfile`, `userAgent`, viewport dimensions,
  `transparent`, `pageRequestPrompt`, `documentRequests`,
  `encryptedMedia`, `softwareVideoDecoding` and `uplink`. In
  `channel.document`, `cookies` is one scalar string containing the
  Cookie header value, empty when there are no cookies. These nested
  fields are the only exception to the two-level object-of-scalars
  rule. A message of another channel version ends the connection. Kodi
  ignores an engine event it does not know; any other message it cannot
  take ends the engine.
- **Bounds:** an engine keeps every field within Kodi's bound for it, so
  that every message, an event Kodi does not take included, fits the
  frame maximum. A URL is at most 8000 bytes, the least RFC 9110 section
  4.1 recommends supporting, and a title as long; a `channel.document`
  request's `mimeType` is at most 255 bytes (RFC 6838 section 4.2) and
  its `cookies` those of one domain, at most 50 of 4096 bytes each, the
  least RFC 6265 section 6.1 asks a user agent to keep; a page request
  is at most 48136 bytes, the largest report of a focused text field.
  Past a bound, the engine does what Kodi would: it cuts a title on a
  character boundary, sends a URL as empty, answers a page request with
  an empty answer and a resource request with none, and loads a document
  itself.
- **Order:** the program reports its abilities (`engine.abilities`), then
  `engine.ready`; Kodi sends nothing before. A transport may report a view
  as created only after both its engine-side view and its platform binding
  have arrived, in either order, and as closed with `view.closed`.

| Operation | Kind, from | Members |
|---|---|---|
| `engine.abilities` | ev, engine | `engine`, `product`, `encryptedMedia`, `cdmFromKodi`, `videoToKodi`, `audioToKodi`, `contentRules` |
| `engine.ready` | ev, engine | none |
| `engine.stop` | ev, Kodi | none |
| `view.open` | ev, Kodi | `view`, `setup` |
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

A view's setup in `view.open` carries `storageProfile`, `userAgent`,
`loadHeaders`, `viewportWidth`, `viewportHeight`,
`documentStartScripts` (each a body with `allFrames`),
`contentFilters` (each a name and its rules as a body),
`contentFilterLists`, `transparent`, `pageRequestPrompt`,
`ownedSchemes`, `documentRequests`, `encryptedMedia` and
`softwareVideoDecoding`. An engine that ignores `encryptedMedia` still
gives a view without encrypted media none, as Kodi's own script takes
the API from its documents.

### The transport on Linux

- **Compositor:** `wl_compositor`, `wl_shm`, `wl_output`, `wl_seat` with
  the XKB keymap of Kodi's libinput keyboard layout on GBM and
  xkbcommon's default elsewhere, compiled when the backend starts, and
  without key repeat of its own, as Kodi sends its repeats as further
  presses; `xdg_wm_base` version 1, where a popup request is a protocol
  error that ends the client; `zwp_linux_dmabuf_v1` version 4 with
  ARGB8888 and ABGR8888 linear and, on GBM, a scanout tranche from when
  a page is shown on a display plane until one is shown on a layer that
  is not; `wp_presentation` and `zwp_text_input_manager_v3`. A surface
  given a `wl_shm` buffer counts as having none: Kodi releases the
  buffer at once and unmaps the surface.
- **Binding:** the protocol `kodi_bridge_v1` binds each view to its
  surface: `kodi_bridge_manager_v1.create_view(id, view, surface)` and
  `kodi_bridge_view_v1.destroy`; a binding for a view Kodi did not open
  is the protocol error `invalid_view`.
- **Keys:** Kodi names the DOM key value each remote key stands for
  (`WebRemoteKeyDomKey()`) and sends keys through the seat as Linux
  input event codes (`WebRemoteKeyInputCode()`); text comes through
  text-input-v3. Kodi's build adds the transport where the Wayland
  server libraries and `memfd_create()` are found, and learns of the
  program's end through `pidfd_open()`.

Each platform-specific backend adds a transport of its own beneath the
same channel. It may show a program's native views in Kodi's window or
hand over shared buffers, depending on the platform API and its process
rules. A platform that can use the Linux transport may do so once its
program-start and memory-sharing facilities provide the required
semantics.

### The sockets

- **Audio (`kodi-web-audio`):** a Unix socket, one connection per sink:
  the sink says HELLO, gives its stream's format (FORMAT) and sends PCM
  or IEC 61937 bursts (DATA), which Kodi plays through AudioEngine; a
  page shared with the sink carries the playback state.
- **Video (`kodi-web-video`, version 2):** a Unix socket on GBM, one
  connection per sink: the sink's HELLO names the view's video
  identifier, which the engine reports on the channel (`view.video`)
  and may change in a view's life, then hands decoded frames as DMA-BUF
  objects for Kodi's video plane, one sink at a time. A sink whose
  identifier no view has reported yet waits for that report; one
  without an identifier is closed. The video socket identifies a view;
  it does not authenticate the sink.
- **Content rules:** Kodi converts Adblock Plus filter lists into
  content rules: JSON in WebKit's content blocker format, limited to
  what Kodi's own matcher decides. The actions are block,
  ignore-previous-rules and css-display-none. A trigger holds
  url-filter, url-filter-is-case-sensitive, resource-type, load-type and
  one of if-domain, unless-domain, if-top-url and unless-top-url. An
  engine that takes such rules applies them; for any other, Kodi decides
  each load.

### What an engine program implements

It is installed as an add-on of the type `kodi.webengine`. It reads its
two connections from `KODI_WEB_CHANNEL` and `WAYLAND_SOCKET`, reports
its abilities (its name and product token, encrypted media, a CDM from
Kodi, video and audio to Kodi, content rules), then `engine.ready`. It
makes each view an `xdg_toplevel` surface bound with `create_view`,
reports it created (`view.created`) with its video identifier
(`view.video`), and draws it into linux-dmabuf buffers at the size Kodi
configures. It applies each view's setup before the first load, with
the content rules or by asking about each load. It turns a
`window.prompt()` call with the setup's marker into a page request and
returns the answer. It takes input from the seat, a repeated press as a
repeat, gives the page the listed DOM key for each remote key, and
takes text through text-input-v3. It keeps its files under the XDG base
directories it is given, and chooses its engine's Wayland platform
itself. The sockets and the CDM are optional, each reported as an
ability where the engine has it.

### Limits of the contract

- No backend acts on the request to pause a page's media
  (`SetViewMediaPaused()`).
- A filter list's compile progress (`filter.progress`) comes from an
  engine program only.
- `input.key`, `input.held` and `filter.check` are defined and handled
  by Kodi when an engine uses those requests.

## Options and trade-offs

- **One engine built into Kodi:** no boundary to keep, but Kodi would
  link the engine and its media stack, share its crashes and tie every
  build of that platform to it. As a separate program, an engine that
  exits or crashes closes only its views, and the next request starts it
  again; the cost is a transport per platform, the channel and the
  bridges.
- **A backend per engine, each engine inside Kodi's process:** each
  would bring its own way to combine the page with Kodi's picture, take
  input and hand over media. With one interface, a client brings any
  engine behind the same backend. Both ways stay open where the platform
  allows them:
  a backend on the platform's own web view runs inside Kodi's process by
  nature, whatever processes the web view itself starts, and an engine
  built for several platforms can come either way.
- **A cross-platform engine beside a platform's web view:** the
  platform's web view brings the platform's encrypted-media and input
  integrations, while an independent engine brings one behaviour across
  several platforms and may support a wider set of engine features. The
  interface leaves the choice open where the platform permits the
  required process and window integration.
- **Script message handlers for page requests:** a page needs the answer
  within the call, which `window.prompt()` returns.
- **Kodi playing all page media (path C everywhere):** Kodi's own CDMs
  would serve every page, but each feature would drive Kodi's player for
  its pages.
- **A key mapping per feature:** features take different keys; one
  router keeps press, release and long press the same for every feature
  and backend.

## Could it be isolated?

Partly. Web apps are add-ons, and Kodi ships none. An engine program
comes as an add-on wherever the platform can run one. The framework is
core: page
layers and the top layer belong to the window systems, the backend
needs Kodi's window and input, and the web player is one of Kodi's
players. Without a backend none of it runs, apart from the assignment
of display planes on GBM and the add-on parser's handling of empty
elements (see What breaks).

## Merge plan

The prerequisites apply to master by themselves, but DRM PRIME applies
on top of capture and GBM on top of DRM PRIME; each later pull request
builds on the ones before. Until web apps, a backend and an engine
land, no page opens. Intermediate breakage: the GBM pull request
changes how Kodi assigns the display planes, for every user, as soon as
it lands, and the pull request of the Linux page layers has them chosen
again when the PRIME decoder or render method setting changes or a
profile loads (see What breaks); each prerequisite states its effects
in its own pull request. One row per pull request this design covers;
lines are added lines, tests included. The stack also holds pull
requests outside this design's scope.

| Wave | PR | Lines |
|------|----|-------|
| 1 Prerequisites | Input: long press by keysym, handlers before actions, action sources | 251 |
| | Settings and dialogs: action settings, derived keyboard windows | 68 |
| | View mode geometry for video a feature places | 514 |
| | Capture: composite of video shown beside the GUI | 398 |
| | DRM PRIME: render area, captures, client buffers | 166 |
| | GBM: plane roles at window creation, by the decoder and render method settings | 1186 |
| | AudioEngine: unpack the frame of an IEC 61937 burst | 72 |
| 2 Core | Page layer, top layer and web view layer | 4805 |
| 3 Linux | Page layers composed and on display planes | 1664 |
| | Wayland host: Kodi as a compositor for its own clients | 3777 |
| | Wayland backend running the engine as a client | 1673 |
| 4 Web apps | Add-on type, web player, OSD, Estuary | 3305 |
| 5 Capabilities | The keys of every remote to the shown view | 1105 |
| | Pointer and touch input to the shown view | 920 |
| | A page that plays media counts as activity | 515 |
| | Content filters | 5149 |
| | Key systems, encrypted media, Widevine CDM | 2276 |
| | A page's video on Kodi's video layer | 4065 |
| | Software video decoding per web app | 118 |
| | Text entry in a page's fields, with Kodi's keyboard | 2542 |
| | The engine's audio through AudioEngine | 2623 |
| | Web player media for JSON-RPC, UPnP and CEC | 1460 |
| 6 Notes | Web view notes for Linux | 402 |

The Core row owns the shared page layer, top layer and web view layer.
The Linux rows own the Wayland host, transport and engine-program path.
The Web apps row owns the web-app add-on and built-in web-player
integration. Any later platform row owns its platform backend, transport
and page-layer follow-up. The HbbTV design uses these shared layers and
does not redefine their ownership.

## Proof of concept (optional)

The whole series is on the branch
[`kodi-web-views`](https://github.com/dangowrt/xbmc/tree/kodi-web-views).
The [Linux notes](https://github.com/dangowrt/xbmc/blob/kodi-web-views/docs/web-views/README.Linux.md)
say how to build and run the backend and WPE WebKit, what the engine
client needs, what ran where, and what is open.

The functional board run passed on an Amediatech X98H TV box (Allwinner
H618) and a Radxa ROCK 5B (Rockchip RK3588). On a NanoPi R5C
(Rockchip RK3568), a protected-video check passed with video reaching
the NV12 plane.

Several HbbTV portals packaged as web add-ons (RAI Play, La7 Play, ARD
Mediathek and arte), as well as a port of VacuumTube packaged as a web
add-on, were tested together with multiple PVR channels, including
switching between channels and to and from the web apps.

## History

- 2026-12-30: Initial proposal.
