# Playback paths and special listings

## Stable item paths, sources resolved at play time

### Kodi builds the path, the backend resolves the source

**Kodi builds every backend item's path from its reference; backends never set paths.** The path is a stable identity without tokens, session ids or server URLs, and doesn't depend on where the item is listed: it is the item's identity path (see [Paths](paths.md#three-kinds-of-paths)). A variant has its own path, so play state per variant follows from it.

**The play URL is asked for when playback starts.** `ResolveSource(source)` asks the source's owner how it can be played: a list of playback options, each a URL, the headers it needs and its play method, in the order the backend prefers them. Kodi plays the first, and skins can show its play method (`Player.PlayMethod`). The list leaves room for [Kodi choosing among the options](#future-addition-choosing-how-a-source-plays) later. A locator (such as a disc playlist or a start and end time) comes later. Once duplicates are folded, the sources of one item can come from several backends, one per member, and Kodi asks the owner of the one it picks. The call is required for every remote backend, with no fallback to a URL from the listing: such URLs go stale (tokens, transcoding sessions). The cost is one call per playback start, which media servers usually want anyway, for example to choose between direct play and transcoding.

**It uses Kodi's existing resolve step:** `IDirectory::Resolve()` sets the item's `DynPath`, as for plugins, PVR and UPnP. The item keeps its stable path, and only `DynPath` gets the URL.

Example, for a movie on a media server:

| Step | Value |
|---|---|
| the item's path, in listings, favourites and the play queue | `media://backends/library.backend.mediaserver/srv-4f2a.anna/items/movie/4711` |
| the source description, from the listing | kind `file`, MIME type `video/x-matroska`, source id `ms-4711-a` |
| `ResolveSource("ms-4711-a")` at play start | one playback option: play method direct play, URL `https://server/Videos/4711/stream?static=true`, header `Authorization: …` |
| what the player gets | `DynPath` = that URL; the item's path stays as above |

### Two steps, two owners

*Item → source* ("which file or stream plays this item") belongs to the backend. *Source → playable* (disc images and folders, Blu-ray playlists, stacks, multi-episode files, plugin, UPnP) stays in Kodi's existing chain. Backends need no resolvers of their own, and a backend that resolves to an ISO on a share gets disc menus and playlist selection for free.

### State and path checks

**Locally kept state is keyed by the stable path:** stream details Kodi detected itself. Play state (play count, last played, resume point) belongs to the backend. A backend that doesn't keep it has none for now, as Kodi ignores what it lists and keeps none itself. Keeping it in Kodi is a possible follow-up, see [Future addition: item state Kodi keeps for backends](#future-addition-item-state-kodi-keeps-for-backends). For backends that keep play state, local state isn't mixed in.

**Code that inspects the path before playback** (stack and disc detection, the resume menu, file-mode filters, lookups next to the file) reads the item's source description instead, which comes with the listing. Only the URL comes at play time. For now the description gives the MIME type, and Kodi resolves a backend item before its stack, disc stub and playlist checks, so a backend can resolve to a stack, a disc image or a Blu-ray folder.

**Local items keep their file and `videodb://` paths**, which are already stable.

## Special listings are queries

Recently added, in progress and recently played are no backend methods of their own, but ordinary listing requests with an existing rule, a sort and a limit:

| Listing | Request |
|---|---|
| Recently added | sort by date added, descending, limit N |
| In-progress movies / episodes / TV shows | rule `inprogress = true` |
| Recently played | rule "last played is set", sort by last played, descending, limit N |

### Filter nodes, not paths

In the libraries and on the home screen they are **filter nodes / smart playlists**, not paths of their own. `system/library` ships recently added, in progress, recently played, singles, box sets and compilations as filter nodes, which list from every backend like any smart playlist. A list for another item type (recently added songs, TV shows) is just another node.

"Last played is set" is written `lastplayed after 1900-01-01`, as there is no "is set" operator for dates. The recently added nodes take their limit from the advanced settings (`<limit setting="videolibrary.recentlyaddeditems">`).

### Sorting and limiting

Combined listings ask every backend for N items, merge, sort and cut to N.

Each backend sorts and limits itself rather than handing back everything. The local video database orders and limits by date added in SQL and, for last played, play count and ratings, reads only the rows up to the page's boundary value. It used to read every row and sort in memory, which is why skins added date rules as a pre-filter. The music database sorted in SQL already. The database backend recognizes these requests and answers them with its existing queries, so local listings stay identical.

### All rules or none

**A backend applies every rule of a query or refuses the whole request.** It never ignores a rule it can't apply; otherwise "in-progress movies" would list every movie. A refusing backend is left out of that listing. Kodi doesn't filter what a backend can't apply: with a sort and a limit, filtering afterwards would return too few items.

**Minimum set:** every backend must support, for each media type it lists, the rules and sorts behind the special listings above (`inprogress`, "last played is set", sorting by date added and last played) and matching by any of a set of external ids (for combined views). Otherwise it would be missing from the home screen widgets and couldn't be merged.

Later, not part of this change: showing in the smart playlist editor which backends can't apply a playlist's rules. This needs backends to declare their supported fields.

## Artwork

**Changed art gets a new URL**, e.g. with a version or hash in it, as Jellyfin's `tag=`. Kodi never checks cached `http(s)` art for changes, and cached art also shows while a backend is down.

**Access description (phase 6, next to resolving sources).** Without it, a backend whose server needs credentials has to put them into its art URLs, and those URLs are the keys of the texture cache and are stored in favourites. A backend may give art as a path relative to its server (a path without a protocol); Kodi stores `media://backends/<provider>/<instance>/art/<relative path>` as the stable URL (key of the texture cache, favourites). Once per session the backend describes its access: base URL plus optional query parameters and headers (tokens). On a cache miss Kodi builds the real URL from it, with no call into the backend. On a changed token or address the backend tells Kodi, which asks for the description again when it next needs it; on 401/403 Kodi asks once. The description is kept in memory only and forgotten when the backend's session ends. This applies to an item's art, its cast's thumbnails and the images it offers to choose from; a chosen image goes back to the backend as the path it gave. Absolute art URLs keep working unchanged.

**Cache size:** Kodi's image cache cleaner already removes art unused for 30 days. Replaced art is cleared right away once change notifications exist: Kodi compares an item's old and new art.

## Writing to backends

**What an item supports comes from its backend:** the add-on declares its capabilities in `addon.xml`, a listed item may narrow them, and Kodi never offers anything else; see [Library backends](backends.md#capabilities).

**One write call for field edits** (play state, user rating, art choice, title, sort title), naming what changed. Relational features (sets, tags, versions) get their own calls when they move to backends. Managing versions and extras stays with the owning backend.

**When a write runs** (dialog edits wait under the busy dialog, others in the background) and what happens while a server is down: see [Performance](performance.md). Either way the windows show the change when the backend reports it (see [Change notifications](#change-notifications)).

**Backend-specific actions** (e.g. "add to the server's collection") are context menu entries the backend add-on declares itself, with a condition on the item's backend; see [Library backends](backends.md#context-menu-entries).

### Choosing artwork

There is one art dialog for every library item, local or remote, and everything in it comes from the item's backend. The local databases are a backend like any other here (see [The local database as a self-contained backend](local-database-backend.md#writes-go-through-the-backend-too)).

1. **The art type.** The user picks an art type from the list the backend gives for the item. "Add art type" appears only if the backend accepts art types of the user's choosing (`addarttype`).
2. **The choices.** The dialog shows the backend's choices for that type: images, and folders the user can open to see more. Examples are the art file next to the media and embedded art (local database), or a server's images from online providers. The dialog lists these through Kodi's file system, under a path of the item (`…/items/<type>/<id>/artchoices/<art type>/`, see [Paths](paths.md#art-paths)). Opening one of the backend's folders asks the backend again, for that folder.
3. **Kodi's own entries** come at the top:
   - "Current", the image the item has now;
   - "None", which removes the image; a backend that doesn't allow that refuses the change like any other write;
   - "Browse", for an image file from Kodi's sources and drives. It appears only if the backend can store such a file (`upload`): the local database stores its path, a remote backend reads the file itself through Kodi's file system and uploads it.
4. **Storing:** the chosen image goes to the backend with the write call.

"Mirror image" (today only for the fanart of video items) is offered only by the local database: a server keeps images, not Kodi's mirrored image URLs. Kodi never offers art types or images from its own settings or from the local database for another backend's items.

## Change notifications

### Who reports

**Whoever stores a change reports it, once per change, whatever caused it**; Kodi only forwards. This applies to the local databases too.

| Event | Names | Example |
|---|---|---|
| item changed | the items, optionally the aspects (`playstate`, `userrating`, `chooseart`, `editdetails`) | a movie marked watched in the server's web interface |
| items added | the items | a new episode on the server |
| items removed | the items | a movie deleted on the server |
| content type changed | a content type such as `movies` or `x-…`, not a Kodi section | many changes at once, e.g. after a scan on the server |
| instance state | online / offline, access changed | the server went down |

**No polling by Kodi:** backends that can't push rely on the listing cache lifetime.

**What an instance has** is asked once it connects, and asked again for the content types of added or removed items, so `Library.HasContent()` and hidden empty content types stay current.

**An unavailable instance stays.** A configured and enabled instance never vanishes from `media://`. It is marked unavailable (the `ListItem` property `library.unavailable`, so skins can show it greyed out) and keeps its context menu (e.g. wake-on-LAN). Library nodes list unavailable instances like any other; there is no option to leave them out.

### What Kodi does with them

1. **Combine** them until the reports pause (~200 ms, at most 1 s), so a burst (a season marked watched, a sync) makes one update and a single change shows at once.
2. **Clear listing caches** per instance and section.
3. **Reload changed items** by reference, and update them in every window. A single item is reloaded through a call of its own, which a backend can answer from its cache; several through a listing by ids.
4. **Clear replaced art** from the texture cache.
5. **Announce a library event** that knows no audio / video split. It names the backend and the item types the change affects, custom ones included.

**One event inside Kodi.** Today a change to a library item can cause up to four signals (library announcement, file announcement, GUI update message, cache invalidation), and each place that writes combines them on its own. Backends and the local databases send one "item changed" event instead; Kodi derives the four signals from it. The JSON-RPC and Python notifications stay as they are.

### Busy state instead of optimistic updates

**No optimistic updates.** While a write is pending, Kodi keeps a busy state per item reference and aspect, shown to skins as e.g. `ListItem.IsUpdating(playstate)` in every view of the item, and disables the matching actions. It shows only after ~250 ms, so the local database never shows it. The windows show the change only once the backend reported it.

The busy state ends:

- with the backend's event;
- on failure: the old state stays, and the user is told;
- after a fallback reload, if no event came within a few seconds.

A backend's event may name the aspects that changed (optional); then only those end, else all of the item's.

### What a change reloads

What a change reloads follows the [type structure](browse-model.md#type-structure). Kodi works out the types a change affects, and the event carries them:

- for changed, added or removed items: their types and every type holding them;
- for a changed content type: its types;
- for an instance going on- or offline: every type it serves.

Windows and widgets reload when they list one of these types, by their listing's content, without asking the library; nothing reloads by video or audio. Added and removed items of one report reload once, not once per item. A changed item is updated in place where it is listed; listings of the types holding it reload. A listing of another backend with an affected type reloads needlessly, which is harmless.

### The GUI reacts, the library doesn't call it

A GUI-side announcement handler (as Kodi already has for sources) turns the library events into window updates: a changed item is updated in every window, and the active window refreshes if it lists an affected type, as it does after a scan today. The GUI needs nothing from the library for that: the event carries what it decides by. The library manager can't be subscribed to by the GUI, as the GUI outlives it; the announcement manager outlives both.

### The local libraries report like any backend

Each feature that changes how changes travel moves the local databases along with it, in a commit right after it. They report through the same path with their backend id (`database/video`, `database/music`).

**Their writers stop updating windows themselves** for what the library reports: updated, added and removed library items. A failed write then shows nothing. Items of no library (a file, a plugin item, a playlist entry) still get the writer's own window update, as nothing else would report them. An item now playing another file or version keeps the writer's update until variants have an identity of their own: the local database lists the versions of a movie as entries with the same id, told apart by their file, which a report can't name.

**Every write a window shows is announced by its database**, so nothing gets lost: user ratings, the default video version and music art, which weren't announced before, are announced first, on their own.

**The old events stay for clients.** The databases keep announcing the `VideoLibrary` / `AudioLibrary` events at the same points for JSON-RPC, Python and UPnP only, until those are moved over; Kodi's own listeners take only the library backend event. Scan and clean started / finished, and export, are the local databases' own and stay `VideoLibrary` / `AudioLibrary` events.

**A scan or clean reports once** when it finishes, as a changed content type, not per item, so windows reload once, as today.

### Not yet

**Planned: an item replaced.** A backend item can get a new identity: a file moved on a server that derives ids from paths, a re-match, entries merged or split. Today that arrives as removed plus added; a report "A is now B" would let windows, busy states, queue entries and favourites follow the item. Added when a backend reports it.

**Backends' events aren't exposed to JSON-RPC and Python yet.** Those know the local libraries' items only, by database id, so a backend item's event would name an item they can't find. Exposing backend items and their events to clients is a follow-up, with a payload carrying the item reference.

## Future addition: choosing how a source plays

Not part of the initial implementation. It can be added later without breaking backends, because we support the concept of play methods from the get-go.

**Play methods** are the terms Jellyfin, Emby and Plex use:

| Play method | What it is |
|---|---|
| `directplay` | the file as it is, streamed by the server |
| `directstream` | the same streams in another container, without re-encoding (a remux) |
| `transcode` | streams the server converts, possibly with tonemapping |
| `directpath` | the file read directly from where the server keeps it, without the server |

### Direct play, direct stream or transcode

**The problem.** A media server decides at play time how it delivers a file, by what the client says it can play. A backend add-on can't tell its server that, because Kodi doesn't tell add-ons which codecs and HDR formats it can decode and show. So a stream the device can't decode is sent as it is, and the playback can fail: black screen due to unsupported or missing codec in ffmpeg; 1 FPS slideshow due to software decoding on an SBC; washed out colors because device can neither show nor tonemap HDR.

**How servers do it.** Jellyfin, Emby and Plex work alike: the client describes what it can play and the highest bitrate it wants, and the server answers how it delivers each source and with which URL. Changing the quality during playback is a new request and a new stream from the current position.

**The concept:**

1. **Kodi says what it can play.** The resolve request carries Kodi's playback capabilities: the video codecs it decodes and up to what (resolution, bit depth, profile, in hardware or in software only), the HDR formats it shows or tonemaps, the largest resolution, and the audio formats it passes through. It also carries the highest bitrate: the bandwidth setting, or the user's choice for this playback.
2. **The backend answers with its playback options,** each also describing what its stream holds (container, codecs, resolution, bitrate).
3. **Kodi chooses and falls back.** It prefers direct play over direct stream over transcode, unless the user wants otherwise for one playback or by a setting. If the chosen option fails when playback starts, Kodi tries the next one. Later, after repeated buffering, Kodi can ask again with a lower bitrate and reopen the stream at the current position.

**Open points for then:** a reliable answer about hardware decoders needs each platform's decoder; whether Kodi can tonemap depends on the decoder it would use (on a Raspberry Pi 4, hardware HEVC goes to a display plane that doesn't tonemap); Kodi can't tell whether software decoding keeps up.

### Direct paths

Users whose media server and Kodi reach the same storage often want Kodi to read the files directly instead of streaming them through the server, as the Jellyfin and Plex add-ons for Kodi offer today ("native mode", "direct paths"). For the Kodi backend (JSON-RPC to another Kodi) it is the natural way, as Kodi isn't a streaming server.

- **The backend offers the file as a playback option** with play method `directpath`; its URL is the file's path as the server sees it. Media servers report it (Jellyfin's `Path` of a media source, Plex's `file` of a part, the `file` of Kodi's JSON-RPC). The path comes only with the resolve answer, so listings don't have to carry it.
- **Kodi maps the path** to one it can open, with prefix mappings the user sets per backend instance (such as `/media/` → `nfs://nas/media/`). Kodi does the mapping, not the add-on, so every backend gets the same feature and the same settings. Paths that are already network paths need no mapping.
- **Kodi plays a mapped direct path first,** wherever the backend listed it, if the file can be reached. Otherwise, or without a mapping, it plays the next option. A share that doesn't answer must not stall playback for long: the check has a short timeout, and a failed mapping is remembered for the session.
- The server sees no playback session then. Play state still reaches it through the update call.

## Future addition: item state Kodi keeps for backends

Not part of the initial implementation. There, a backend that doesn't store the play state has none: Kodi ignores what it lists and keeps nothing, and its items offer no watched marks, resume or user rating. A follow-up could have Kodi keep this state itself, for read-only servers, simple add-ons serving a fixed list, or servers where the user has no write access.

**Storage: a database of its own**, not the video database's `files` / `bookmark` tables. Those are keyed by path, belong to the video library (songs and custom types don't fit), and are touched by its cleanup and migrations. Instead, an item state database per profile (`special://profile/Database/`, like the others) with one table keyed by the item reference:

| Column | |
|---|---|
| `backend`, `type`, `id` | the item reference (`<provider>/<instance>`, media type incl. custom `x-` types, the backend's id); primary key. A variant id once variants exist (6.3) |
| `playcount`, `lastplayed` | play state |
| `resume`, `total` (+ player state) | resume point |
| `userrating` | user rating |
| `updated` | when Kodi last changed the row |

Each aspect is kept only for a backend that doesn't store it itself (per capability: `playstate`, `userrating`), and the columns of an aspect are empty where Kodi keeps nothing. Indexes on `(backend, lastplayed)` and `(backend, type, id)` serve listings and lookups.

**What it makes possible:**
- Watched marks, resume, mark watched / unwatched and user ratings for every backend's items, with the same menus and skin labels as elsewhere (Kodi answers the capabilities `playstate`, `resume`, `userrating` for such a backend).
- Per-profile state for backends, also where the server knows only one user.
- Listings by play state or rating, through rewriting (below): in progress, recently played, unwatched, smart playlists with `playcount` / `lastplayed` / `inprogress` / `userrating` rules.
- Kodi reports its writes as a backend would (change notifications), so windows and widgets update the same way.

**How listings use it:** every listing of a backend goes through `CLibraryManager::ListFrom()`, which applies the rows of the listed items (one query per listing, by reference). Rules on a kept aspect are answered by Kodi: it evaluates the rule on its rows and gets the set S of matching ids, then replaces the rule for that backend with an `id` rule: `id is S` if an item without a row doesn't match (`playcount > 0`, `inprogress`), `id is not (kept ids − S)` if it does (`playcount = 0`). Rule groups (AND / OR) keep their structure, and the backend never sees the kept fields. Sorting by a kept aspect can only be done by Kodi: when the query restricts the listing to kept rows (recently played, in progress), Kodi sorts S itself, takes the page and asks the backend for those ids.

**Pitfalls:**
- **One source per aspect.** Kodi's rows must be the only source of an aspect it keeps; what the backend lists for it is ignored. Mixing (Kodi's row replaces the listed value, or field by field) gives states nobody can explain. If a backend later declares the capability (an add-on update, a server upgrade), Kodi's rows of that backend are hidden; pushing them to the backend once, or dropping them, is a decision to make.
- **Queries get an `id` rule.** `id` with `is` / `is not` and many values becomes part of the minimum rule set every backend supports. Lists can be long (unwatched in a large library excludes every watched id); server APIs have URL limits. A backend that can't take the list refuses the request, as the rule contract allows, and the listing fails for it.
- **Sorting without a restriction** (all movies by play count or rating) would need the whole listing from the backend; such requests are refused for these backends rather than paged wrongly.
- **Folders:** a TV show's or season's watched / total episode counts can't come from the backend, and computing them means knowing every episode id of the show. Either such counts are left out, or Kodi lists the episodes (expensive for large shows).
- **Identity:** rows are keyed by the backend's ids. A re-created instance with another id, or a server that renumbers its items after a rebuild, orphans them. Storing the item's external ids with the row (6.1) would let Kodi re-attach them.
- **Orphans:** no scan tells Kodi an item is gone. Rows go with reported removals (`notifyRemoved`) and with a removed instance (after asking); an unavailable instance must never lose them.
- **Two places for local and backend state:** the local library keeps its own play state; combined listings (recently played across all backends) merge through the manager anyway, so this only matters for code reading a database directly.
- **Backups and profiles:** a new database file to include in profile copies and backups, with migrations of its own.

A first, path-keyed version (in the video database) was built and removed again; it is preserved on branch `keep/kodi-kept-playstate` (the `ListFrom()` hook, the split in `UpdateItem()`, Kodi reporting its own writes, tests).

## Open points

None. Paths: see [Paths](paths.md#three-kinds-of-paths); paths during the transition: see [The local database as a self-contained backend](local-database-backend.md#paths-during-the-transition); how calls run: see [Performance](performance.md).
