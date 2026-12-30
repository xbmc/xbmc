# Playback paths and special listings

## Stable item paths, sources resolved at play time

### Kodi builds the path, the backend resolves the source

**Kodi builds the path of every backend item from its reference; backends never set paths.** The path is a stable identity. It contains no tokens, session ids or server URLs, and it doesn't depend on where the item is listed: it is the item's identity path (see [Paths](paths.md#three-kinds-of-paths)). A variant has a path of its own, so state that is kept per variant follows from its path.

**Kodi asks for the URL to play when playback starts.** It calls `ResolveSource(part)`, which asks the owner of the source how a part of the source can be played. A source of one file has one part; for a stack, Kodi resolves each part when it plays it. The owner answers with a list of playback options, in the order it prefers them. Each option has a URL, the headers the URL needs, and its play method.

- Kodi plays the first option, and skins can show its play method (`Player.PlayMethod`). The list leaves room for [Kodi choosing among the options](#future-addition-choosing-how-a-source-plays) later.
- The playback options deliver the whole part. If the item is only a section of it, such as one episode of a file that holds several, the source description from the listing carries a locator, and Kodi gives it to the player with the option it plays (see [library model](library-model.md#relations-between-nodes)).
- Once duplicates are folded, the sources of one item can come from several backends, one per member. Kodi then asks the owner of the source it picks.
- The call is required for every remote backend, and there is no fallback to a URL from the listing, because such URLs go stale (tokens, transcoding sessions). The cost is one call each time playback starts. Media servers usually want that call anyway, for example to choose between direct play and transcoding.

**This uses Kodi's existing resolve step.** `IDirectory::Resolve()` sets the item's `DynPath`, as it does for plugins, PVR and UPnP. The item keeps its stable path, and only `DynPath` gets the URL.

An example, for a movie on a media server:

| Step | Value |
|---|---|
| the item's path, in listings, favourites and the play queue | `media://backends/library.backend.mediaserver/srv-4f2a.anna/items/movie/4711` |
| the source description, from the listing | kind `file`, MIME type `video/x-matroska`, one part with the id `ms-4711-a` |
| `ResolveSource("ms-4711-a")` when playback starts | one playback option: play method direct play, URL `https://server/Videos/4711/stream?static=true`, header `Authorization: …` |
| what the player gets | `DynPath` = that URL; the item's path stays as above |

A playback option, as resolving a source returns it:

| Property | Value | Description |
|---|---|---|
| URL | text | where Kodi reads the source from |
| headers | map of name to value, optional | HTTP headers the URL needs, such as `Authorization` |
| play method | `directplay`, `directstream`, `transcode` or `directpath` | how the server delivers the source; `directplay` unless said otherwise (see [play methods](#future-addition-choosing-how-a-source-plays)) |

### Two steps, two owners

Playing an item takes two steps, and each has its own owner:

- *From the item to its source* ("which file or stream plays this item") is the backend's job.
- *From the source to something playable* stays in Kodi's existing chain: disc images and folders, Blu-ray playlists, stacks, files holding several episodes, plugins and UPnP.

So backends need no resolvers of their own. A backend that resolves an item to an ISO on a share gets disc menus and playlist selection for free.

### State and path checks

**State that Kodi keeps locally is keyed by the stable path.** That state is the stream details Kodi detected itself. The progress (finish count, last used, current position) belongs to the backend. A backend that doesn't keep progress has none for now: Kodi ignores what it lists and keeps none itself. Kodi keeping it is a possible follow-up, see [Future addition: item state Kodi keeps for backends](#future-addition-item-state-kodi-keeps-for-backends). For backends that keep progress, no local state is mixed in.

**Code that inspects the path before playback reads the item's source description instead.** This is the code for detecting stacks and discs, the resume menu, filters by file mode, and lookups of files next to the item. The source description comes with the listing; only the URL comes when playback starts. The description gives the kind of source, its MIME type, and its ordered parts, each with its locator. Kodi resolves a backend item before its checks for stacks, disc stubs and playlists, so a backend can resolve to a stack, a disc image or a Blu-ray folder.

**Local items keep their file and `videodb://` paths**, which are already stable.

### Playing an item with variants

An item with variants is played like this (see [Library model](library-model.md#variant)):

1. **One variant in progress:** Kodi asks, as for any item with a resume point, whether to resume or start from the beginning. The resume entry names the variant: "Resume "Director's Cut" from 1:02:30".
2. **Several variants in progress:** the same dialog has one resume entry per variant in progress, each with its name and its position.
3. **"Play from the beginning", or nothing in progress:** Kodi plays the default variant. Without a default, it asks which variant to play, with the list of variants and their labels.
4. **A variant played directly** (from a flattened listing, the list of an item's variants, or a favourite) plays that variant, and asks only about its own resume point.

The local database always has a default version for a movie with versions, so step 3 asks only for backends and media types without a default.

## Special listings are queries

Recently added, in progress and recently played aren't backend methods of their own. They are ordinary listing requests, with an existing rule, a sort and a limit:

| Listing | Request |
|---|---|
| Recently added | sort by date added, descending, limit N |
| In-progress movies / episodes / TV shows | rule `inprogress = true` |
| Recently played | rule "last played is set", sort by last played, descending, limit N |

### Filter nodes, not paths

In the libraries and on the home screen, these lists are **filter nodes or smart playlists**, not paths of their own. `system/library` ships recently added, in progress, recently played, singles, box sets and compilations as filter nodes, which list from every backend like any smart playlist. A list for another item type, such as recently added songs or TV shows, is just another node.

"Last played is set" is written as `lastplayed after 1900-01-01`, because there is no "is set" operator for dates. The recently added nodes take their limit from the advanced settings (`<limit setting="videolibrary.recentlyaddeditems">`).

### Sorting and limiting

For a combined listing, Kodi asks every backend for N items, merges them, sorts them and cuts the result to N.

Each backend sorts and limits itself, rather than handing back everything. The local video database orders and limits by date added in SQL. For last played, play count and ratings, it reads only the rows up to the boundary value of the page. It used to read every row and sort in memory, which is why skins added date rules as a pre-filter. The music database already sorted in SQL. The database backend recognizes these requests and answers them with its existing queries, so local listings stay identical.

### All rules or none

**A backend applies every rule of a query, or it refuses the whole request.** It never ignores a rule it can't apply, because otherwise "in-progress movies" would list every movie. A backend that refuses is left out of that listing. Kodi doesn't filter afterwards what a backend can't apply: with a sort and a limit, filtering afterwards would return too few items.

**There is a minimum set of rules.** For each media type it lists, every backend must support the rules and sorts behind the special listings above: `inprogress`, "last played is set", and sorting by date added and by last played. It must also support matching by any of a set of external ids, for combined views. A backend without them would be missing from the home screen widgets and couldn't be merged.

Later, and not part of this change: the smart playlist editor could show which backends can't apply a playlist's rules. For that, backends need to declare the fields they support.

## Artwork

**Changed art gets a new URL**, for example with a version or a hash in it, like Jellyfin's `tag=`. Kodi never checks cached `http(s)` art for changes, and cached art also shows while a backend is down.

**The access description (phase 6, next to resolving sources).** The problem it solves: without it, a backend whose server needs credentials has to put them into its art URLs. Those URLs are the keys of the texture cache, and they are stored in favourites. With the access description:

- A backend may give art as a path relative to its server, which is a path without a protocol. Kodi stores `media://backends/<provider>/<instance>/art/<relative path>` as the stable URL, which is the key of the texture cache and what favourites store.
- Once per session, the backend describes how its server is reached: a base URL, plus optional query parameters and headers (tokens). When an image isn't in the cache, Kodi builds the real URL from this description, without a call into the backend.
- When the token or the address changes, the backend tells Kodi, and Kodi asks for the description again the next time it needs it. When the server answers 401 or 403, Kodi asks once.
- The description is kept in memory only, and forgotten when the backend's session ends.
- This applies to an item's art, the thumbnails of its cast, and the images the backend offers to choose from. A chosen image goes back to the backend as the path the backend gave.
- Absolute art URLs keep working unchanged.

The access description:

| Property | Value | Description |
|---|---|---|
| base URL | text | what relative paths are added to, such as `https://server:8096/` |
| query parameters | map of name to value, optional | parameters every request needs, such as `api_key` |
| headers | map of name to value, optional | HTTP headers every request needs, such as `Authorization` |

**Cache size:** Kodi's image cache cleaner already removes art that wasn't used for 30 days. Once change notifications exist, replaced art is cleared right away: Kodi compares the old and the new art of an item.

## Writing to backends

**What an item supports comes from its backend.** The add-on declares its capabilities in `addon.xml`, a listed item may narrow them, and Kodi never offers anything else; see [Library backends](backends.md#capabilities).

**One write call covers field edits**: progress, user rating, the choice of art, title and sort title. The call names what changed. Relational features (sets, tags, variants) get calls of their own when they move to backends. Managing variants and extras stays with the backend that owns them.

**When a write runs** is described in [Performance](performance.md): edits from a dialog wait under the busy dialog, and other writes run in the background. The same section describes what happens while a server is down. Either way, the windows show the change when the backend reports it (see [Change notifications](#change-notifications)).

**Actions specific to a backend**, such as "add to the server's collection", are context menu entries that the backend add-on declares itself, with a condition on the item's backend; see [Library backends](backends.md#context-menu-entries).

### Choosing artwork

There is one art dialog for every library item, local or remote, and everything in it comes from the item's backend. Here the local databases are a backend like any other (see [The local database as a self-contained backend](local-database-backend.md#writes-go-through-the-backend-too)).

1. **The art type.** The user picks an art type from the list the backend gives for the item. "Add art type" appears only if the backend accepts art types of the user's choosing (`addarttype`).
2. **The choices.** The dialog shows the backend's choices for that art type: images, and folders the user can open to see more. Examples are the art file next to the media and embedded art (local database), or a server's images from online providers. The dialog lists them through Kodi's file system, under a path of the item (`…/items/<type>/<id>/artchoices/<art type>/`, see [Paths](paths.md#art-paths)). Opening one of the backend's folders asks the backend again, for that folder.
3. **Kodi's own entries** come at the top:
   - "Current", the image the item has now;
   - "None", which removes the image. A backend that doesn't allow that refuses the change, like any other write;
   - "Browse", for an image file from Kodi's sources and drives. It appears only if the backend can store such a file (`uploadart`). The local database stores the file's path; a remote backend reads the file itself through Kodi's file system and uploads it.
4. **Storing.** The chosen image goes to the backend with the write call.

"Mirror image" (today only for the fanart of video items) is offered only by the local database, because a server keeps images, not Kodi's mirrored image URLs. Kodi never offers art types or images from its own settings or from the local database for the items of another backend.

## Change notifications

### Who reports

**Whoever stores a change reports it, once per change, whatever caused it.** Kodi only forwards the report. This applies to the local databases too.

| Event | Names | Example |
|---|---|---|
| item changed | the items, and optionally the aspects (`progress`, `userrating`, `chooseart`, `editdetails`) | a movie marked watched in the server's web interface |
| items added | the items | a new episode on the server |
| items removed | the items | a movie deleted on the server |
| items replaced | pairs of an old item and the item it is now | a movie matched again that got a new id |
| content type changed | a content type such as `movies` or `x-…`, not a Kodi section | many changes at once, for example after a scan on the server |
| instance state | online or offline, access changed | the server went down |

**Kodi doesn't poll.** For backends that can't push changes, listings are refreshed when the listing cache expires.

**What an instance has** is asked once it connects. It is asked again for the content types of added or removed items, so that `Library.HasContent()` and the hiding of empty content types stay current.

**An unavailable instance stays.** A configured and enabled instance never disappears from `media://`. It is marked as unavailable with the `ListItem` property `library.unavailable`, so skins can show it greyed out, and it keeps its context menu (for example wake-on-LAN). Library nodes list unavailable instances like any other; there is no option to leave them out.

### What Kodi does with them

1. **Combine** reports until they pause (about 200 ms, at most 1 s). A burst, such as a season marked watched or a sync, makes one update, and a single change still shows at once.
2. **Clear the listing caches** of the instance and section.
3. **Reload the changed items** by reference, and update them in every window. A single item is reloaded with a call of its own, which a backend can answer from its cache; several items are reloaded with a listing by ids.
4. **Clear replaced art** from the texture cache.
5. **Announce a library event** that doesn't split audio and video. It names the backend and the item types the change affects, custom types included.

**There is one event inside Kodi.** Today a change to a library item can cause up to four signals: a library announcement, a file announcement, a GUI update message and a cache invalidation. Each place that writes combines them on its own. Instead, backends and the local databases send one "item changed" event, and Kodi derives the four signals from it. The JSON-RPC and Python notifications stay as they are.

### Busy state instead of optimistic updates

**Kodi doesn't update optimistically.** While a write is pending, Kodi keeps a busy state per item reference and aspect. Skins see it in every view of the item, for example as `ListItem.IsUpdating(progress)`, and Kodi disables the matching actions. The busy state shows only after about 250 ms, so with the local database it never shows. The windows show the change only once the backend has reported it.

The busy state ends:

- with the backend's event;
- on failure: the old state stays, and the user is told;
- after a fallback reload, if no event came within a few seconds.

A backend's event may name the aspects that changed. If it does, only the busy state of those aspects ends; otherwise all of the item's end.

### What a change reloads

What a change reloads follows the [type structure](browse-model.md#type-structure). Kodi works out which types a change affects, and the event carries them:

- for changed, added, removed or replaced items: their types, and every type that holds them;
- for a changed content type: its types;
- for an instance going online or offline: every type it serves.

Windows and widgets reload when they list one of these types. They decide by the content of their listing, without asking the library, and nothing reloads just because it is video or audio. Items added or removed in one report cause one reload, not one per item. A changed item is updated in place where it is listed, and listings of the types holding it reload. A listing of another backend with an affected type reloads needlessly, which is harmless.

### A replaced item

**A replaced item keeps its place.** Sometimes a backend gives an item a new id, although for the user it is still the same movie or episode. For example:

- The user refreshes the item, and the backend stores it again under a new id.
- The user picks a different match for the item from an online database, and the backend keys its items by that match.
- The server builds its ids from file paths, and the file was moved.
- Two entries of the same movie are merged into one.

A change of the item's information alone, such as a new title, keeps its id and is reported as a changed item.

The backend reports a new id once, as "the old item is now this item", and not as a removal plus an addition. Kodi then does the following:

- Windows and widgets put the new item where the old one was listed, and load it by its new reference.
- An open info dialog follows the item and shows the new one.
- The busy state of the old item ends, as with any report about it.
- The playing item and the entries of the play queue take the new reference, so their progress is stored for the new item.

When two entries are merged, the backend reports the entry that goes away as replaced by the one that stays. When one entry is split into several, the backend reports the old entry as replaced by one of the new entries, and the other new entries as added.

### The GUI reacts, the library doesn't call it

A GUI-side announcement handler, like the one Kodi already has for sources, turns library events into window updates. A changed item is updated in every window, and the active window refreshes if it lists an affected type, as it does after a scan today. The GUI needs nothing from the library for that, because the event carries everything it decides by. An open info dialog updates its item from the same events, so it stays open after a refresh and shows the refreshed information. The GUI can't subscribe to the library manager, because the GUI outlives it; the announcement manager outlives both.

### The local libraries report like any backend

Each feature that changes how changes travel moves the local databases along with it, in a commit right after it. The local databases report through the same path, with their backend ids (`database/video`, `database/music`).

**Their writers stop updating windows themselves** for what the library reports: updated, added and removed library items. A failed write then shows nothing. There are two exceptions, where the writer keeps its own window update:

- Items that belong to no library, such as a file, a plugin item or a playlist entry, because nothing else would report them.
- An item that now plays another file or version, until variants have an identity of their own. The local database lists the versions of a movie as entries with the same id, told apart only by their file, and a report can't name a file.

**Every write that a window shows is announced by its database**, so nothing gets lost. User ratings, the default video version and music art weren't announced before; they are announced first, in changes of their own.

**The old events stay for clients.** The databases keep announcing the `VideoLibrary` and `AudioLibrary` events at the same points, but only for JSON-RPC, Python and UPnP, until those are moved over. Kodi's own listeners take only the library backend event. Scan and clean started and finished, and export, belong to the local databases alone and stay `VideoLibrary` and `AudioLibrary` events.

**A scan or clean reports once**, when it finishes, as a changed content type rather than per item. So windows reload once, as they do today.

### Not yet

**Events of backends aren't exposed to JSON-RPC and Python yet.** Those interfaces know only the items of the local libraries, by database id, so an event of a backend item would name an item they can't find. Exposing backend items and their events to clients is a follow-up, with a payload that carries the item reference.

## Future addition: choosing how a source plays

This isn't part of the initial implementation. It can be added later without breaking backends, because play methods are part of the concept from the start.

**Play methods** are the terms that Jellyfin, Emby and Plex use:

| Play method | What it is |
|---|---|
| `directplay` | the file as it is, streamed by the server |
| `directstream` | the same streams in another container, without re-encoding (a remux) |
| `transcode` | streams the server converts, possibly with tonemapping |
| `directpath` | the file read directly from where the server keeps it, without the server |

### Direct play, direct stream or transcode

**The problem.** A media server decides at play time how it delivers a file, based on what the client says it can play. A backend add-on can't tell its server that, because Kodi doesn't tell add-ons which codecs and HDR formats it can decode and show. So a stream the device can't decode is sent as it is, and playback can fail in several ways:

- a black screen, because ffmpeg doesn't support the codec or lacks it;
- a slideshow at 1 FPS, because a single-board computer decodes in software;
- washed-out colours, because the device can neither show HDR nor tonemap it.

**How servers do it.** Jellyfin, Emby and Plex work alike. The client describes what it can play and the highest bitrate it wants, and the server answers how it delivers each source and with which URL. Changing the quality during playback is a new request, and a new stream from the current position.

**The concept:**

1. **Kodi says what it can play.** The resolve request carries Kodi's playback capabilities: the video codecs it decodes and up to what (resolution, bit depth, profile, in hardware or only in software), the HDR formats it shows or tonemaps, the largest resolution, and the audio formats it passes through. It also carries the highest bitrate: the bandwidth setting, or the user's choice for this playback.
2. **The backend answers with its playback options.** Each option also describes what its stream holds: container, codecs, resolution and bitrate.
3. **Kodi chooses, and falls back.** It prefers direct play over direct stream, and direct stream over transcoding, unless the user wants otherwise for one playback or by a setting. If the chosen option fails when playback starts, Kodi tries the next one. Later, after repeated buffering, Kodi can ask again with a lower bitrate and reopen the stream at the current position.

**Open points for then:**

- A reliable answer about hardware decoders needs the decoder of each platform.
- Whether Kodi can tonemap depends on the decoder it would use. On a Raspberry Pi 4, for example, hardware HEVC goes to a display plane that doesn't tonemap.
- Kodi can't tell whether software decoding keeps up.

### Direct paths

Users whose media server and Kodi reach the same storage often want Kodi to read the files directly, instead of streaming them through the server. The Jellyfin and Plex add-ons for Kodi offer this today ("native mode", "direct paths"). For the Kodi backend (JSON-RPC to another Kodi) it is the natural way, because Kodi isn't a streaming server.

- **The backend offers the file as a playback option** with the play method `directpath`. Its URL is the file's path as the server sees it. Media servers report this path: Jellyfin as the `Path` of a media source, Plex as the `file` of a part, and Kodi's JSON-RPC as `file`. The path comes only with the answer to the resolve request, so listings don't have to carry it.
- **Kodi maps the path** to one it can open, with prefix mappings that the user sets per backend instance (such as `/media/` → `nfs://nas/media/`). Kodi does the mapping, not the add-on, so every backend gets the same feature and the same settings. Paths that are already network paths need no mapping.
- **Kodi plays a mapped direct path first**, wherever the backend listed it, if the file can be reached. Otherwise, or without a mapping, it plays the next option. A share that doesn't answer must not stall playback for long, so the check has a short timeout, and a failed mapping is remembered for the session.
- The server then sees no playback session. The progress still reaches it through the update call.

## Future addition: item state Kodi keeps for backends

This isn't part of the initial implementation. In the initial implementation, a backend that doesn't store progress has none: Kodi ignores what it lists and keeps nothing, and its items offer no watched marks, resume or user rating. A follow-up could have Kodi keep this state itself, for read-only servers, simple add-ons that serve a fixed list, or servers where the user has no write access.

**The state would be stored in a database of its own**, not in the video database's `files` and `bookmark` tables. Those tables are keyed by path and belong to the video library, so songs and custom types don't fit, and the video library's cleanup and migrations touch them. Instead, there would be an item state database per profile (in `special://profile/Database/`, like the others), with one table keyed by the item reference:

| Column | |
|---|---|
| `backend`, `type`, `id` | the item reference (`<provider>/<instance>`, the media type including custom `x-` types, the backend's id); the primary key. A variant id once variants exist (6.3) |
| `finishcount`, `lastused` | finish count, last used |
| `position`, `length` (+ player state) | current position |
| `userrating` | user rating |
| `updated` | when Kodi last changed the row |

Kodi keeps the progress or the user rating of a backend's items only if the backend asks for it in its declaration. The backend decides this separately for each: it may, for example, store user ratings on its server and let Kodi keep the progress. A backend that neither stores progress itself nor asks Kodi to keep it has no progress for its items ([Who stores what the user changes](backends.md#who-stores-what-the-user-changes)). Where Kodi keeps only the progress of a backend's items, the user rating column of their rows stays empty, and the other way round. Two indexes keep listings and lookups fast: one on the backend and the last played date, and one on the item reference (backend, type and id).

**What it makes possible:**

- Watched marks, resume, marking watched or unwatched, and user ratings for the items of every backend, with the same menus and skin labels as elsewhere. Kodi answers the capabilities `progress`, `resume` and `userrating` for such a backend.
- State per profile for backends, also where the server knows only one user.
- Listings by progress or rating, through rewriting the query (see below): in progress, recently played, unwatched, and smart playlists with `playcount`, `lastplayed`, `inprogress` or `userrating` rules.
- Kodi reports its own writes as a backend would (change notifications), so windows and widgets update the same way.

**How listings would use it.** Every listing of a backend goes through `CLibraryManager::ListFrom()`, which applies the rows of the listed items, with one query per listing, by reference.

- Kodi answers the rules on an aspect it keeps. It evaluates the rule on its rows and gets the set S of matching ids. Then it replaces the rule, for that backend, with an `id` rule:
  - `id is S`, if an item without a row doesn't match the rule (`playcount > 0`, `inprogress`);
  - `id is not (kept ids − S)`, if an item without a row does match (`playcount = 0`).
- Rule groups (AND, OR) keep their structure, and the backend never sees the fields Kodi keeps.
- Only Kodi can sort by an aspect it keeps. When the query restricts the listing to rows Kodi keeps (recently played, in progress), Kodi sorts S itself, takes the page, and asks the backend for those ids.

**Pitfalls:**

- **One source per aspect.** Kodi's rows must be the only source of an aspect it keeps, and what the backend lists for that aspect is ignored. Mixing the two, whether Kodi's row replaces the listed value or they are combined field by field, gives states nobody can explain. If a backend later declares the capability (an add-on update, a server upgrade), Kodi's rows for that backend are hidden. Whether to push them to the backend once, or to drop them, is still to be decided.
- **Queries get an `id` rule.** `id` with `is` and `is not` and many values becomes part of the minimum set of rules every backend supports. The lists can be long: "unwatched" in a large library excludes every watched id, and server APIs have limits on URL length. A backend that can't take the list refuses the request, as the rule contract allows, and the listing then fails for that backend.
- **Sorting without a restriction**, such as all movies by play count or rating, would need the whole listing from the backend. Such requests are refused for these backends, rather than paged wrongly.
- **Folders.** The watched and total episode counts of a TV show or season can't come from the backend, and computing them means knowing every episode id of the show. Either such counts are left out, or Kodi lists the episodes, which is expensive for large shows.
- **Identity.** Rows are keyed by the backend's ids. An instance that is created again with another id, or a server that renumbers its items after a rebuild, leaves the rows orphaned. Storing the item's external ids with the row (6.1) would let Kodi attach them again.
- **Orphans.** No scan tells Kodi that an item is gone. Rows are removed with reported removals (`notifyRemoved`) and with a removed instance, after asking the user. An unavailable instance must never lose them.
- **Two places for local and backend state.** The local library keeps its own play state. Combined listings, such as recently played across all backends, merge through the manager anyway, so this only matters for code that reads a database directly.
- **Backups and profiles.** It is a new database file, which profile copies and backups must include, and it needs migrations of its own.

A first version keyed by path (in the video database) was built and removed again. It is preserved on the branch `keep/kodi-kept-playstate`: the hook in `ListFrom()`, the split in `UpdateItem()`, Kodi reporting its own writes, and tests.

## Open points

None. For paths, see [Paths](paths.md#three-kinds-of-paths); for paths during the transition, see [The local database as a self-contained backend](local-database-backend.md#paths-during-the-transition); for how calls run, see [Performance](performance.md).
