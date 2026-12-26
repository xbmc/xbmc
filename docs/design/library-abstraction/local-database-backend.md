# The local database as a self-contained backend (needs discussion)

**Goal:** code outside the database classes doesn't care which backend an item comes from. Everything specific to `videodb://` / `musicdb://` sits behind the local database backend, which talks to the rest of Kodi only through the backend interface. It is two backends, one per database (`database/video`, `database/music`, see [Library backends](backends.md#the-local-library-is-two-instances)).

## What Kodi asks the database about today

About 180 places outside the database classes check `IsVideoDb()` / `IsMusicDb()` or parse database paths (roughly 75 video, 45 music, 60 core). They answer only about ten questions:

| Question | Places | Answered in the new model by |
|---|---|---|
| Which file is behind this library item? (file name and path labels, art and NFO next to the file, disc stubs, existence checks, saving playlists, favourites) | ~45 | the **source description** that comes with the listing; for local sources it includes the file |
| Is this listing from the library, not files? (no stacking, no tag reading, no Scan button, advanced filter) | ~25 | the **listing knows its request** (gap 1) |
| Which node kind is this listing? (view state, sort, labels, content type, start folders) | ~25 | the listing's request (gap 1), node kinds |
| Can the user edit, delete, refresh or mark this item watched? | ~12 | **capabilities** |
| Build a path to the show, season, set, album, extras or parent | ~25 | **relations** and stable paths |
| Which database id is this? Load the details from the database | ~15 | the **reference**, and loading an item by reference (gap 3) |
| Is this an "All …" entry or an overview node? | ~12 | **structure Kodi builds itself** (gap 2) |
| Are these the same item? (favourites, path comparison) | ~8 | **comparing references** |
| Caching and invalidating listings | ~8 | change notifications from backends |
| Kodi's UPnP server: classes, parents, editing | ~18 | node kinds and relations; edits through the backend |
| Database-only by nature: scanning, scrapers, cleaning, refresh jobs, party mode SQL, the version and set managers, JSON-RPC `VideoLibrary` / `AudioLibrary` | ~30 | **moves into the database backend** |

## Gaps the design has to close

1. **A listing knows its request.** Every listing carries the request that produced it (kind, parent, query, sort) and a title. This replaces most of the path parsing: view states and sort defaults, window titles, "play from here" (siblings are taken from the request, not from the parent of a path), the filter dialog, and queries that must survive navigation (today options such as `?xsp=` / `?filter=` inside the path). View states are kept per kind instead of per path.
2. **Structure Kodi builds itself is no backend node:** overview and menu nodes, "Top 100", "All seasons", "All albums" and the other "All …" entries, grouping movies into sets, flattening seasons. Kodi builds them from listing requests ("All seasons" is "the episodes of this show"); backends never see them, and the special `-1` ids disappear. **Long term**, backends can offer their own views (`…/views/…`, phase 9) as an alternative to the library nodes Kodi ships; what Kodi builds itself is then the default for backends without views.
3. **Loading an item by reference.** External playlists, Android intents, JSON-RPC `Player.Open`, `showinfo` links and details loaded before playback rebuild an item from nothing but a path today. Backends get a call that loads one item by its reference.
4. **Playlists hold references.** Queueing a library item today copies the file path from its tag, and the item's identity is recovered later through extra properties. With stable item paths, the queue holds the item itself and its source is resolved at play time.
5. **From a source back to an item** (optional, local database): the song behind a CUE sheet and offset, library information shown in file mode, play state when a library file is played from the file view.
6. **Music needs more kinds and rules:** discs as children of an album, sources as a facet, original year; compilations, box sets and singles as query rules. The database gives its music artists and its video people as persons with roles ([People](browse-model.md#people)): the artists of albums and songs in the roles `albumartist` and `artist`, the contributors of songs in theirs (the database spells them `AlbumArtist`, `Composer`, …; matched case-insensitively), the cast, directors and writers in theirs.
7. **Relations may cross sections:** a music video and its music artist or album, today matched by name, become *related* links resolved by external ids (MusicBrainz).
8. **Actions provided by the backend:** content and scraper settings for a source, scanning, linking a TV show, removing an item whose file is missing. These are management screens of one backend, not generic capabilities, and other backends get no such API: their libraries are managed with their own tools. The database backend contributes them, as context menu add-ons do. Changing sets, variants, extras and tags are capabilities every backend can declare ([Capabilities](backends.md#capabilities)).
9. **More capabilities:** file operations and "is remote" (today database paths count as local and read-only by definition), marking whole facet nodes (genres, years, …) watched.

## Writes go through the backend too

Every write to a library item goes through the item's backend, the local databases included: progress, user rating, art, title and sort title, refresh and removal. Dialogs and jobs ask the library manager and never check which backend an item belongs to, so each of them works one way for every item.

Whether a write is offered is the item's capability, for local items too ([How Kodi answers](backends.md#how-kodi-answers)). The database backend answers with what its databases can do, such as no user rating for artists; what the GUI can do is the GUI's layer, the same for every backend. Until the local library moves behind the database backend, Kodi's own tables answer for local items and mix both.

Behind the database backend, Kodi's existing code does the work as it does today; the database backend passes the requests on to it. The detailed work stays in helper classes outside the database backend, so it doesn't grow into one large class: for art, the video art handlers (`IVideoItemArtworkHandler`) and a music counterpart made from the code the music info dialogs have today. They list the choices (scraped images, the art file next to the media, embedded art) and turn the chosen image into what the database stores (embedded art, the order of fanart).

Side effects that a dialog performs today after a write, such as updating the art of the song that is playing or a set's folder thumbnail, react to the library's change event instead, so they happen whoever made the change.

## Party mode is generic

Party mode turns a smart playlist into a shuffled queue: today it fetches all matching song and music video ids in random order once (every song comes once before any repeats) and loads the details of the next few whenever the queue runs low. Nothing in that needs the database:

| Step | Generic version |
|---|---|
| Rules from the smart playlist | the listing request's query; a backend that can't apply a rule is left out |
| Shuffled list of ids | per backend a random-order listing that returns **references only**, merged and shuffled |
| Filling the queue | loading the next items by reference (gap 3), in batches |

Listings that return references only are useful elsewhere too (counts, "has content", matching duplicates). For very large remote libraries, the fallback is random pages per backend, weighted by its number of matching items, with a history of references to avoid repeats.

## Code that expects `CFileItem`s or VFS listings

Model records are only the backend boundary. The `media://` directory turns them into `CFileItem`s, so everything that lists through the VFS keeps working as before: windows, skin widgets, `xbmcvfs.listdir`, JSON-RPC `Files.GetDirectory`, favourites, playlists, the directory cache. What changes:

1. **Opening stable item paths as files.** Tag readers, NFO and art lookups, MIME detection, `Files.PrepareDownload` and the web server open item paths as files. Kodi already translates `videodb://` file paths into the real file (`CVideoDatabaseFile` / `CMusicDatabaseFile`); a `media://` file does the same through the backend, with the resolved source cached briefly. Background jobs that would open remote files (thumbnail extraction, probing) skip backend items.
2. **File operations** (copy, move, delete, rename) are refused for backend items, through a capability.
3. **Sources and variants on the `CFileItem`.** Checks before playback need the source description. The item keeps a pointer to its model record, as it does for its video, music or PVR tags.
4. **Add-ons that identify the playing item by its file** get the resolved URL, as they do for plugin items today; it can contain tokens. They should use the info tag and external ids.
5. **Database ids in notifications and APIs** (JSON-RPC notifications, `getDbId()`, context menu add-ons) are empty for backend items.
6. **Kodi's own UPnP server and web interface** keep serving the local library.

## Module before add-on

Structurally the database backend should be self-contained enough to become a preinstalled, mandatory add-on. Today it depends on `CDatabase`, settings, scrapers, NFO handling, the texture cache and the sources view, so a separate binary add-on isn't realistic soon. The proposal is a **built-in module behind the add-on boundary**: it talks to Kodi only through the backend interface and the actions it provides. That is the strongest test that the binary interface (phase 7) is complete, and packaging it as an add-on stays a later decision, not a rewrite.

## Paths during the transition

Skins compare `Container.FolderPath` and `ListItem.Path` with `videodb://` paths (window titles, header icons, recognising sets), Estuary included. Agreed approach:

- **Transition (first):** while no backend other than the local database is enabled for a media type, Kodi reports the `videodb://` / `musicdb://` path of its listings, inside Kodi and to skins. Whether a backend has content doesn't matter, so a path doesn't change when a backend finishes a sync. The library nodes Kodi ships and Estuary can then use `media://` paths only, and local-only setups behave exactly as before. Skins that compare paths don't match combined listings once a backend is enabled (potential breaking change). The local databases also appear under `media://backends/database/video/…` and `media://backends/database/music/…`, for a "browse by backend" node.
- **Skin opt-in (follow-up proposal):** skins declare that they don't rely on database paths; for the others, Kodi converts paths in their info labels. On its own this changes nothing, because Kodi still reports database paths internally.
- **End state (last):** once the places above ask references and listing requests instead of paths, Kodi uses `media://` paths internally, and only skins that haven't opted in get converted paths.
- **Estuary** moves off `videodb://` / `musicdb://` with the transition step: its nodes, widgets and actions use `library://` / `media://`, and its few path conditions use `Container.Content` / `ListItem.DBType`, which work either way.

## Order

1. Listings carry their request (gap 1) and Kodi builds its own structure (gap 2): removes most of the path parsing.
2. Loading items by reference and playlists holding references (gaps 3 and 4).
3. The remaining capabilities (gap 9).
4. The database's management screens become actions it provides (gap 8).
