# Roadmap

The order of the phases is a proposal. It may change depending on what the proof of concept shows, for example the library model coming together with the Python add-on backends.

## Prerequisites

### Phase 0: playing a section of a source

Independent of everything else here; its testing and discussion can happen while the library work goes on.

- **0.1** Players get the section of a source to play in one way: a start and an end time, an index, or both. CUE tracks and audiobook chapters (start and end offsets) and Blu-ray playlists (an index) move to it. A player says which sections it can play; Kodi prefers one that can, and saves no progress for an item whose section the player used can't play
- **0.2** VideoPlayer plays a section given by times, as PAPlayer does for a CUE track: playback starts at the start and stops at the end, and the time shown, seeking, chapters and progress are within the section. It also starts a DVD at a title given by an index
- **0.3** The local databases fill it: an episode in a file that holds several gets its start and end, an episode on a disc its playlist. The scanner stores them; the episode bookmarks and playlist paths of existing databases are read as sections. This is a change to the video database and its scanner, for the maintainers of the video library: where an episode's end comes from when only its start is known, and how a resume point a file's episodes share today is split among them

### Phase 1: item capabilities

Library features were gated by ad-hoc checks in dialogs, context menus and skins (`DBID` / `DBType` / `IsPlugin`). One resolver answers this instead; backends later become one more origin in it. Plugin listings that set a database id can no longer edit the library item that id belongs to.

- **1.1** `KODI::MEDIA::Can(item, capability)`: coarse flags (progress, resume, rating, edit, art, refresh, delete, sets, tags, variants, extras, …) per item origin, including the profile write lock
- **1.2** The video info dialog asks the item
- **1.3** The music info dialogs, the video context menus and the music window ask the item
- **1.4** `ListItem.Can(capability)` for skins
- **1.5** Estuary uses `ListItem.Can(…)` where it stood in for "is editable"
- **1.6** The version manager dialog opens read-only for an item whose origin can't manage versions, instead of not opening at all. Later, a backend that supports it can offer single actions in it, such as merging two items into versions of one

### Phase 2: item identity and browse model

- **2.1** An item reference on `CFileItem` (see [Browse model and identity](browse-model.md)), filled from the integer id for local items
- **2.2** Code that only needs "which item is this" (dialogs, context menus, capabilities, play state) uses the reference; SQL code keeps the integer id

### Phase 3: backend seam, database only

No visible change; the existing tests stay green, and tests with a fake backend show that requests really go through the manager.

- **3.1** Backend interface and manager; the local library is two backends, one per database (`database/video`, `database/music`); first users: `Library.HasContent()` / `Library.HasRole()`
- **3.2** The special listings (recently added, in progress, recently played, singles, box sets, compilations) as filter nodes, which list through the manager like any smart playlist
- **3.3** The database backends answer listing requests with their existing queries; database paths stay inside them
- **3.4** The type structure: which item types hold which, as lookup tables in the media core
- **3.5** Change notifications: a library event without the audio / video split, carrying the backend and the types a change affects; a dispatcher combining reports; windows and widgets update from it; the local databases report through it, and their writers stop updating windows themselves

## Implementation

### Phase 4: add-on backends (Python)

- **4.1** A library query can name the backend instance it lists from
- **4.2** Add-on type `kodi.library.backend`, one backend per enabled instance. Instances reuse the generic instance settings only PVR clients use so far; Python add-ons need a small API extension for them (until then: one instance)
- **4.3** Python backends as resident objects in the add-on's service, module `kodilibrary`
- **4.4** `media://` paths: identity, combined and browse paths; Kodi sets every path
- **4.5** The `backends` library node; unavailable instances stay listed, marked
- **4.6** Combined views across all instances: each instance sorts, the manager merges; duplicates show twice for now. From here, a query without a backend lists combined, so filter nodes, smart playlists, widgets and `Library.*` conditions include every backend. Skins get `ListItem.BackendName`, `BackendIcon`, `BackendProvider`, `Backend`, and a user-chosen `BackendBadge` / `BackendColor` to show where an item comes from
- **4.7** Kodi reports database paths while only the local database serves a media type; Estuary's nodes and widgets switch to `library://` / `media://`

After phase 4, remote content can be browsed and played in the standard views; its items have plugin-level capabilities until phase 5.

Order in practice: phases 3–5 are built against the backend interface with the database backends and a fake backend; the add-on parts of each step come as separate commits right after it and are meant to be PR'ed late, together. Where a step changes how changes travel, the local databases follow in a commit right after it too.

### Phase 5: write-back

Backends report capabilities per item, and edits go to the item's backend (one `UpdateItem(reference, changes)`; relational features get their own calls). The windows update from the backend's report of the change (3.5).

- **5.1** The capability resolver asks the item's backend
- **5.2** Progress: finish count, last used, resume point
- **5.3** User rating
- **5.4** Artwork choice
- **5.5** Title and sort title
- **5.6** Refresh and delete
- **5.7** Busy state: `ListItem.IsUpdating(aspect)` while a write waits for its backend
- **5.8** Sets and tags
- **5.9** Managing variants and extras stays with the owning backend; listing them moves to "Related items" (below)

### Related items: variants and extras from providers (needs discussion)

Variants and extras don't have to come from the item's own backend. A provider gets an item (reference plus IMDb/TMDB/TVDB ids) and returns related items of a kind (variant, extra, maybe trailer); Kodi merges what every provider returns. Providers can be:

- the owning backend: the local database's versions and extras, Jellyfin's media sources;
- other backends with the same external ids: the same movie on another server or in the local library is listed as a variant;
- standalone services that own no items: e.g. an extras add-on looking up trailers and featurettes by TMDB id.

See [Library model](library-model.md) for how variants, extras and related media fit the node model. This shares the matching by external ids with folding duplicates (phase 6). Consequences: item references carry external ids, backends can be looked up by external ids, Kodi offers variants and extras where any provider has some, while managing them stays with the owning backend, and the lookup itself happens lazily (info dialog, play time) because skins evaluate `ListItem.Can(...)` for every listed item.

### Phase 6: library model

- **6.1** Core: external ids on item references, the source description (one source per item, with a MIME type and one or more parts, each with an optional locator), sources resolved at play time, edits naming the item by its reference
- **6.2** Access descriptions: a backend describes once per session how its server is reached (base URL, query parameters, headers such as tokens), and Kodi keeps the description in memory only. Art given relative to the server is stored as `media://backends/<provider>/<instance>/art/<relative path>`, so credentials don't end up in the texture cache or in favourites ([Artwork](playback-and-listings.md#artwork))
- **6.3** The record model (common and type metadata, categories, tags, links) as the add-on APIs' data, the bridges building the list items; later records across the backend interface
- **6.4** Variants: an item's own backend gives them, as a hint in listings and as a detail, with labels of the types their content type declares (edition, release, …), browsed by label; several sources per variant come with folding (6.6)
- **6.5** Relations: extras, related items, people and sets by reference, through providers
- **6.6** Folding duplicates across backends, with one source per member below a variant; episode orders per show

### Type add-ons: custom content types, item types and media groups

Content types, their item types and media groups are declared by type add-ons in `addon.xml` (extension point `kodi.library.types`), Kodi's own included; backends only say which content types they serve. See [Type declarations and custom types](browse-model.md#type-declarations-and-custom-types) and [Custom media groups](browse-model.md#custom-media-groups). The type structure (3.4) is its groundwork.

- **T.1** The extension point: a content type with its media groups, label, icon, item types and the types they hold, browse nodes, sort and filter criteria, and the types of its variants' labels. Declared in a shared type add-on or in a backend add-on next to `kodi.library.backend`
- **T.2** Kodi's own content types, item types and groups move into the required system add-on `kodi.library.types`; the C++ tables are checked against it and rebuilt when type add-ons are enabled, disabled or updated
- **T.3** Names: custom content types, item types and groups start with `x-`; a name is unique across type add-ons (the first declaration wins, others are ignored with a warning). An item type name means one thing across every content type and group: a photo album is `x-photoalbum`, not Kodi's `album`
- **T.4** Custom media groups (id, label, icon): a library root built from the group's content types (`library://<group>/`) with its own `backends` node, `Library.HasContent`-style conditions, and skins choosing views by the group
- **T.5** Every declared content type combined across the backends serving it (`media://x-…/`), with the declared sort and filter criteria in the sort menus and the filter dialog
- **T.6** `parent.<art type>` on every item: the art of its nearest holder under a fixed name, for generic views of custom types ([browse model](browse-model.md#the-art-of-an-items-parents))

Later: a generic library window that can show any group, with an entry for skins' home menus and per-group settings such as default views and sort. Until then a custom group's content is reached through its library nodes and `media://` paths (widgets, favourites).

### Phase 7: binary add-on backends

- **7.1** A kodi-dev-kit instance type, designed from the proven Python interface

### Phase 8: onboarding

- **8.1** Kodi discovers servers in the network (mDNS, SSDP, as declared by backend add-ons) and offers to install and set up the matching add-on

## Later

### Search, suggestions and up next

Lists the user doesn't browse to, but asks for. They make a backend more than the source of a library, but they are listing requests like any other, so backends stay backends. The GUI may call them media servers or services.

- **Search** is a `search` rule holding the user's text. Each backend decides where it searches for the content type asked: the local databases search titles, original titles and people for videos, and artist, album and song titles for music; a service uses its own search. Like every rule, it combines with others and can be part of a smart playlist. For mixed media, Kodi asks one listing per content type and shows the results grouped by type. A service ranks its results by relevance, and rankings of different backends can't be compared, so a combined result keeps each backend's order within its results. `search` becomes part of the minimum set of rules every backend supports.
- **Up next** is built by Kodi, as it builds "All seasons": the holders in progress, sorted by last used, each with its first unfinished child, and the items in progress that have no holder, such as a movie with a resume point. It works for every holder whose children have an order, such as the episodes of a show or the movies of a set. That order, and what it leaves out (such as specials), is declared with the type. A backend whose service has such a list of its own (Jellyfin's "next up") may answer the whole listing in one call.
- **Similar items** are a relation of an item, next to sequels and soundtracks ([relations between nodes](library-model.md#relations-between-nodes), 6.5).
- **Suggestions** are orders a backend declares, such as "suggested" (recommended for the user) or "popular". Skins list them by their name for a content type across every backend that declares them. Lists of one service only, such as its trending titles, are server views.

### Phase 9: if wanted

- Built-in UPnP backend, remote Kodi backend
- Item state Kodi keeps for backends that don't store it (progress, user rating), in a database of its own; see [Future addition: item state Kodi keeps for backends](playback-and-listings.md#future-addition-item-state-kodi-keeps-for-backends)
- Server views (`…/views/`): a server's own structure, through one optional backend call
- Choosing how a source plays: direct play, direct stream or transcode by what Kodi says it can play, and direct paths mapped per backend; see [Future addition: choosing how a source plays](playback-and-listings.md#future-addition-choosing-how-a-source-plays)
- Rating system add-ons: rating systems declared with their region, the media types they rate and the minimum age of each value, installed automatically for the user's region; Kodi shows the content rating of the user's system, filters and sorts by age, and can offer parental control ([library model](library-model.md#common-metadata-by-type))
- Deprecating `videodb://` / `musicdb://` in favour of `media://`, with at least one release of overlap
- JSON-RPC, on top of v15
- mixed content listings for collections
