# Library backend abstraction

**Status:** Proposed

**Author:** da-anda
**Affected areas:** video and music library, library windows, info dialogs and context menus, playback (play state, version chooser), smart playlists and library nodes, file system (new `media://` paths), Python add-on API (new add-on type `kodi.library.backend`, module `kodilibrary`), skins (`ListItem.Can(…)`, `ListItem.Backend*`)
**Related PRs:** #31157 (back navigation to library filter nodes), #31077 (stream details of plugin items), #29071 (version ids, overlaps with the play state writers)
**Forum thread:** [GitHub discussion #31078](https://github.com/xbmc/xbmc/discussions/31078)

## Summary

For a very long time, users wanted a good multi-seat solution for KODI (client -> server).
Until now the "solution" was a shared MySQL database along with path substitutions and other
shenanigans. Others use python plugins to import plugin content into the local database, masking
as local files. All of these however are more a hack than an actual solution to the problem.
The goal of any of these hacks is to make content from remote media servers (another Kodi, Jellyfin, Emby, Plex, UPnP, …) appear in the normal Movies, TV shows and Music views, widgets and info dialogs, with play state, ratings and artwork, without syncing it into the local database first, and without the need to keep things in sync. To get there, a library backend interface/abstraction is added behind the existing library code and the local databases become its first backends. A new library model between backends and GUI lets features like versions from several sources, extras and related media be built without changing the database schema.
Without a remote backend enabled, nothing changes for users or skins. With one or more enabled, the user can browse a consolidated library over all backends that behaves and feels just like before. Skins will have to migrate to the already existing `library://` paths and/or filter based smartplaylists instead of directly referencing `musicdb://` or `videodb://` in order to get the consolidated library content in widgets.

## Why

Today our library and database structure has limitations, which developers have to circumvent with media type specific hacks. And since our video and music library code drifted apart quite significantly, adding feature A for one content type did not also make it work for the other. `VideoVersions` is a good example of that. It not only works just for video, but exclusively for movies and it was a struggle to get into KODI in a somewhat clean way. The overall concept of a variant (version) for an item applies to any media though, like different qualities of episodes, songs, images (raw+jpg), ...

Content from streaming services or other media server backends can currently only be offered as plugin listings by add-ons, which lose most library features, or by writing into the local database, which then has to be kept in sync and would break instantly if we would lock our databases for security or data integrity reasons. UPnP content is browsable through `upnp://`, but outside the library. Sharing a library between Kodi instances needs a shared MySQL/MariaDB database.

By abstracting our library via a generic structure, the UI itself must only support the overall concept of collections (tvshows, albums, sets, boxsets, ...), items and variants (versions, ...) once. How this structure is built and handed over to the UI is up to the respective backends.
The standard views show every connected backend by default, also when the local database is empty: a user with only a remote media server gets the same library experience as one with a local library.

Further benefits:

- **Long-awaited library features become possible without touching the database schema:** versions and extras from any source, related media, mixed collections, multi-episode discs. They're presentation over the library model, not new tables.
- **A new local library can be developed next to the current one**, as a second provider, and tested in parallel without touching the code that lists, shows or edits items. (Scanning isn't part of the backend interface yet, so it would bring its own import at first.)
- **Other media types** fit the same architecture: content types, Kodi's and custom (`x-…`) ones, are declared by type add-ons (`kodi.library.types`; Kodi's own in a required system add-on), each in one or more media groups (video, audio, picture, game, or a group a type add-on declares: where Kodi shows it, not how it plays) and with its nodes and sort and filter criteria; backends say which they serve (see [browse model](browse-model.md)), and a picture or game library wouldn't need a local database first. Each type is still its own project (media types, query fields, nodes, library-aware windows).
- **One place for item capabilities and one item identity** simplify dialogs, context menus and skins, whatever backends exist.

## What it touches

- **Library core (new):** the backend interface, the library manager, the item reference and the type structure, in `xbmc/library/`. The interface builds on the existing library query work (`CLibraryQuery`, `LIBRARY_QUERY`, `media/LibraryQueryDatabase.h`, `VIDEO::LIBRARY`).
- **Video and music databases:** they become the backends `database/video` and `database/music`. The schema doesn't change, and how data gets into the databases (sources, scanning, scrapers, cleaning) stays untouched.
- **GUI:** the library windows, the info dialogs, the context menus, the "Manage" dialogs, the version and set managers, the filter dialog and the view states. They ask an item what it supports and identify it by its reference instead of its database id.
- **Playback:** saving the play state goes to the backend that keeps it; resume, stream details, playlists and party mode work with backend items.
- **File system:** a new `media://` protocol for combined and per-backend listings. `videodb://` and `musicdb://` keep meaning the local databases.
- **Add-ons:** a new add-on type `kodi.library.backend` and the Python module `kodilibrary`. Python add-ons need a small API extension to have several instances, as PVR clients have.
- **Skins:** `ListItem.Can(…)`, the `ListItem.Backend*` labels and `media://` paths for combined views. Estuary is changed to use them.

Details per area are in [Implications and compatibility](compatibility.md). <!-- TODO: maintainers notified -->

## What breaks

The hard rule is that without a library backend enabled, nothing changes: listings, paths, smart playlists and skins behave exactly as before, and tests pin the output. The database schema doesn't change.

One change applies without a backend: plugin listings that set a database id can no longer edit the library item that id belongs to, which should have never been possible to begin with (phase 1).

Once a backend is enabled:

- Smart playlists, the library's filter nodes, widgets and `Library.*` conditions include remote items. Grouped listings (genres, years, …) point at `media://` paths.
- Backend items have no database id. `DBID`-based skin actions, scripts and context-menu add-ons don't apply to them.
- Skins with hard-coded `videodb://` / `musicdb://` paths keep working, but show only the local library there until they switch to `library://` / `media://` paths.
- Locked media sources don't cover backend content, because locks work by path. A backend serves its content already filtered by its server for the user it logs in as, so parental controls are the server's; each Kodi profile can log in as its own server user.
- Combined views ask every backend, so a slow server slows them down. This needs timeouts and a per-instance "include in combined views" setting.

No migration of user data is needed. The binary add-on API doesn't expose `CFileItem`, and the Python `ListItem` API stays.

## Proposal

This proposal has two goals that build on each other:

1. **A presentation that isn't bound to the database structure.** What the library can show (versions, extras, related media, collections, …) is defined by a library model, not by the tables behind it. Long-awaited features can then be built on the model, in parallel with the current database and without changing it.

2. **A library that is more than the local database.** With the library model detached from the database, Kodi's library could show content from **remote media servers** (UPnP/DLNA, another Kodi, Jellyfin, Emby, Plex, …) as real library content: in the normal Movies, TV shows and Music views, the home screen widgets and the info dialogs, with watched state, ratings and artwork, and without syncing it into the local database first.

For the first goal, the proposal **separates how the library is presented from how it is stored**. A library model between the backends and the GUI (items, variants, sources, collections, people and their relations; see [Library model](library-model.md)) lets Kodi present things the current database structure can't express, and lets that work happen **in parallel with, and without changing, the current database**:

- versions from several sources: editions and qualities side by side, the same movie from another server as a version;
- extras that don't have to come from the item's own library, e.g. a service looking them up by TMDB id;
- related media across types: a TV show and its movies, a movie and its soundtrack;
- collections holding movies and TV shows in a meaningful order;
- several episodes on one disc, or one episode in several versions;
- a reworked local library developed as a second backend, next to the current one.
- less media type specific views and quirks all over the place

The proposal puts a **library backend** interface behind the existing library code. The local databases become the first backend; remote media servers are further backends, built in (UPnP) or provided by add-ons. It's split into small steps; the first three phases change nothing visible and are useful on their own.

```mermaid
flowchart LR
  UI["Library views, widgets,<br/>info dialogs, skins"] --> LM["Library model<br/>(items, variants, sources, relations)"]
  LM --> M["Library manager"]
  M --> DB["Local database backends <br/>(videodb:// / musicdb://)"]
  M --> UPNP["UPnP servers<br/>(built in)"]
  M --> ADDON["Add-on backends<br/>(remote Kodi, Jellyfin, …)"]
```

### Principles

- **Build on master.** The library query work (`CLibraryQuery`, `LIBRARY_QUERY`, `media/LibraryQueryDatabase.h`, `VIDEO::LIBRARY`) already separates what a query asks from the SQL behind it. The backend interface goes there, not into a parallel stack.
- **Small, independently mergeable steps.** The local databases become "just the first backend" before any other backend exists.
- **Built in or add-on.** UPnP would be built in (Kodi has the client); servers with their own API are typically add-ons; a remote Kodi could be either.
- **Backends apply a query completely or refuse it.** Every backend supports the rules and sorts behind the special listings; for anything else it applies every rule of a query or declines it, never part of it.
- **Existing paths keep working.** `videodb://` / `musicdb://` keep meaning the local databases, so skins, add-ons and favourites don't break.
- **Python first, binary later.** The C API is designed once the interface has proven itself.
- **Kodi is the frontend, not a backend's admin tool.** The backend interface carries what a media player needs: listing, playing, play state, ratings, art choice, small edits, refreshing an item, and change reports. How a library is managed (its sources, scanning, scrapers, cleaning) is the backend's own business, done with its own tools; the local databases are one such library, and their management screens stay theirs, not part of the abstraction. So how the data gets into our local databases stays untouched (refactoring this is a project on its own)
- **Out of scope:** exposing backends through Kodi's own JSON-RPC API (could be done later if desired) and merging the info tags into one (persisted info from backend vs videoplayer).

### Design

The details are in separate files next to this one:

| Topic | In short |
|---|---|
| [Library backends](backends.md) | A backend is a provider (the database, an add-on, the built-in UPnP client) plus an instance (one configured server), identified as `<provider>/<instance>` with an id the backend declares, so paths survive re-creating an instance. An add-on declares in `addon.xml` the content types it can serve and the capabilities it supports; every backend answers the same calls (list, get item, update, art, refresh, remove, and later resolve source) and reports its changes. |
| [Paths](paths.md) | `media://<section>/…` lists combined from every backend, `media://backends/<provider>/<instance>/…` one instance; identity paths per backend, combined paths keyed by external ids for nodes several backends have, browse paths for the rest; backends set no paths; `videodb://` / `musicdb://` keep meaning the local databases. |
| [Browse model and identity](browse-model.md) | Items and collections are nodes; one listing call ("children of this node, of this kind, narrowed by this query"); an item reference `{backend instance, type, id}` plus external ids; people are one kind, roles sit on the link; backends serve content types (movies, TV shows, …, or custom ones in a group), not UI sections. |
| [Library model](library-model.md) | Storage, model and presentation are separated. Backends answer in model records: media items, variants, sources, collections, categories and tags, people, and typed relations (child, variant, related, person; extras are related nodes of an owned type), resolved by internal reference or external ids and loaded lazily. |
| [Playback paths and special listings](playback-and-listings.md) | Kodi builds stable item paths; backends resolve sources at play time; recently added, in progress and recently played are ordinary queries, and a backend applies every rule or refuses; artwork; change notifications from the backend that stores a change, with a busy state instead of optimistic updates. |
| [The local database as a self-contained backend](local-database-backend.md) | What Kodi asks the database about today, the gaps that remain (listings know their request, structure Kodi builds itself, loading items by reference, …), party mode as a generic feature, what changes for code expecting `CFileItem`s, and paths during the transition. |
| [Implications and compatibility](compatibility.md) | Without a backend enabled nothing changes; the main risk is the identity audit. |
| [Performance](performance.md) | Local-only setups pay nothing noticeable; remote backends need paging, caching, parallel calls and timeouts; how calls run (progressive results, cancellation, resident Python backends). |

### Related, not in scope

**Live metadata providers:** showing e.g. a current actor biography from a provider of choice instead of what was stored at scan time. That's a layer over the backends and a project of its own; this plan keeps it possible by fetching details separately from listings and carrying external ids in item references.

## Options and trade-offs

- **Plugin listings (today):** they need no change in Kodi, but plugin items lose most library features. They don't appear in the library views, widgets or smart playlists, and they have no play state or ratings on the server.
- **Syncing remote content into the local database:** the library features work, but the copy has to be kept in sync with the server. Add-ons write into a database that isn't theirs, which breaks as soon as the databases are locked for security or data integrity.
- **A shared MySQL/MariaDB database:** this works only between Kodi instances, and needs a database server.
- **Browsing `upnp://` as files:** this is available today, but outside the library.
- **A parallel library stack next to the existing code:** it could be written more freely, but it would duplicate the query, listing and GUI code. This proposal builds on the library query work on master instead.
- **Binary add-on backends first:** this would freeze a C API before the interface has proven itself. Python backends come first, binary ones in phase 7.

## Could it be isolated?

Partly. The backends themselves are isolated: remote servers are served by add-ons of the new type `kodi.library.backend`, and a built-in UPnP backend would be optional. The interface has to be in core, because the library views, info dialogs, smart playlists, widgets and play state handling are core code, and an add-on can't make its content appear there as library content.

Phases 1 to 3 (item capabilities, item identity, the backend interface with the local databases as the only backends) change nothing visible and are useful on their own.

## Merge plan

Each step of a phase is meant as its own PR. The steps of each phase, with a checkbox per merged step, are in [roadmap.md](roadmap.md).

| Phase | What | Visible change |
|---|---|---|
| **Prerequisites** | | |
| 1 | Item capabilities: one place that answers "what does this item support" | `ListItem.Can(…)` for skins |
| 2 | Item identity and a generic browse model | none |
| 3 | Backend interface and manager, with the local databases as the only backends; the type structure | none |
| **Implementation** | | |
| 4 | Python add-on backends, `media://` paths, combined views | remote content in the library (dummy python backend for testing) |
| 5 | Change notifications, then write-back: play state, ratings, art, edits per backend | windows update from what a backend reports; library features for remote items |
| 6 | Library model: items, variants, sources and relations as the backend boundary, before phase 7 freezes it | versions, extras and related media from any backend or service; duplicates folded |
| 7 | Binary add-on backends | none |
| 8 | Onboarding: Kodi discovers servers in the network and offers the matching backend add-on | "Jellyfin server found, add it?" |
| **Alongside** | | |
| — | Type add-ons: content types, item types and media groups declared in `addon.xml`, Kodi's own in a required system add-on | custom content (home videos, audiobooks, …) in the library, also in groups of its own |
| — | The local database as a self-contained backend: code outside the database classes stops asking about `videodb://` / `musicdb://` | none |
| **Later** | | |
| 9 | More built-in backends, server views, … | |

Expected intermediate breakage: none until phase 4. From phase 4.6 on, with a backend enabled, the changes listed under [What breaks](#what-breaks) apply.

## Proof of concept

Phases 1 to 5 are implemented and working on the branch [`da-anda/xbmc` `feat/library-backends`](https://github.com/da-anda/xbmc/tree/feat/library-backends). Backend items can be browsed, shown and edited, but not played yet: backends resolve sources at play time, which comes with the library model in phase 6.

Add-ons to test with:

- [`library.backend.test`](https://github.com/da-anda/library.backend.test): serves preset test content (movies, TV shows, music videos, music) offline, applies Kodi's queries, sorting and paging as a server would, and supports every phase 5 capability. Its settings pick the preset and the media types it serves.
- [`library.backend.kodi`](https://github.com/da-anda/library.backend.kodi): shows the movies and TV shows of another Kodi instance in the network, read through its JSON-RPC API.
- [`library.backend.jellyfin`](https://github.com/da-anda/library.backend.jellyfin): shows movies,TV shows, music videos and music of a Jellyfin instance. Offers near feature parity with a local database (editing title and sorttile, choosing art, ratings, ...).

To test: build the branch, install one of the add-ons and enable it in Add-ons > My add-ons > Library backends. Its content then appears in the normal library views and widgets, and under Videos/Music > Library backends.


## Open questions

1. Is `LIBRARY_QUERY` / `media/LibraryQueryDatabase.h` the right seam, and does this fit with the library query, playlist and JSON-RPC v15 work in progress?
2. Would `PERSON` + role be welcome in `MEDIA::TYPE`, next to the recent `ACTOR` / `DIRECTOR` / `WRITER`?
3. Is a `MUSIC::LIBRARY` one-call layer (3.2) already planned?
4. Is there interest in a proper way for add-ons to reference library items, now that faked database ids no longer allow edits (phase 1)?
5. Would a built-in UPnP backend be welcome, alongside or instead of browsing `upnp://` as files?
6. Any objections to the `media://` grammar, while `videodb://` / `musicdb://` stay?
7. From 4.6 on, should existing smart playlists list from every backend, or stay local unless edited?
8. Would extending the Python API for add-on instances be acceptable, or is there a preferred way?
9. Versions and extras from providers: is this direction welcome? Where should the version chooser and play state per version live when versions come from several backends, and should "trailer" become a relation kind?
10. Library model: is a model record next to the existing info tags (identity, variants, sources, typed relations) welcome as the backend boundary, with `CFileItem` built only for presentation?
11. Variants: is "same external id means variant, otherwise a separate item" the right rule, and should the edition be a free label or a known set (theatrical, director's cut, extended, …)?
12. Collections: should sets become able to hold mixed types (movies and TV shows) with an explicit order, as media server collections do?
13. Locks: media source locks work by path and don't cover backend content. Is it acceptable that backends serve their content filtered by their server for the user they log in as, with a Kodi-side lock per backend instance as a possible later addition?
14. Skins: is "backend items have no `ListItem.DBID`; use `ListItem.FolderPath` / `ListItem.Backend*`" acceptable, or should skins get a generic item id label (the reference as a string)?
15. The local database as a self-contained backend: is moving everything specific to `videodb://` / `musicdb://` (including scanning, scraper settings and the management dialogs) behind the database backend welcome, as a built-in module first and possibly a preinstalled add-on later?
16. Python library backends (module `kodilibrary`) report changes through one method per event (`notifyChanged()`, `notifyAdded()`, `notifyRemoved()`, …). Would you prefer a single `notify()` taking event classes (`kodilibrary.ItemsChanged(…)`)?

## History

- 2026-12-13: Proposed as a design document. Earlier versions of this design were discussed in [GitHub discussion #31078](https://github.com/xbmc/xbmc/discussions/31078).
