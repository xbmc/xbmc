# Paths

Kodi builds every path of backend content itself; backends set no paths and see none (see [Backends set no paths](#backends-set-no-paths)). This file lists the paths, explains which node gets which kind of path, and how nodes several backends have are combined.

## Sections and instances

| Path | Lists |
|---|---|
| `media://movies/…`, `media://tvshows/…`, `media://musicvideos/…`, `media://music/…` | **combined:** that media type from every instance, the local database included |
| `media://backends/` | every backend instance |
| `media://backends/<provider>/<instance>/` | how to browse one instance: "Library", plus "Server views" if offered |
| `media://backends/<provider>/<instance>/content/movies/…` | one instance, by content type, Kodi's own and declared custom ones |
| `media://backends/<provider>/<instance>/views/<view-id>/…` | one instance, by the server's own structure (phase 9) |
| `media://backends/<provider>/<instance>/items/<type>/<id>/…` | one node of one instance, by its identity (see [Three kinds of paths](#three-kinds-of-paths)) |
| `media://backends/<provider>/<instance>/art/<relative path>` | no listing: an image of the instance (see [Art paths](#art-paths)); phase 6 |

Below the section, combined and per instance alike, a path continues with `<node>/[<id>/…]`, for example `movies/movie/` or `tvshows/tvshow/<show>/<season>/`. The query is a URL option.

**A node is named after the kind it lists, as declared:** the section's item types (`movie`, `tvshow`, `album`, `song`) and Kodi's facets (`category`, `tag`, `set`, `year`, `person`, `role`, `variant`). A content type's declaration lists the kinds it is browsed by, each with a label that names its node; the path segment is the declared name as it is, singular, as no plural rule fits every type, and it is never shown. The same holds below an item: its variants are `…/items/movie/<id>/variant/`.

**Only names of fixed or prefixed vocabularies are nodes:** Kodi's item types and facets, and custom item types (`x-…`), which share one namespace unique across type add-ons. Category types, Kodi's and custom ones (`x-platform` for games), are below `category`. Names of open vocabularies, which content types declare and which grow, come one level below the facet they belong to, so a declaration can never clash with a node, also not with one Kodi adds later: a role below `role` (`…/role/director/`, the people in that role) and below a person's `role` (`…/person/<id>/role/director/`), a type of variant label below `variant` (`…/variant/edition/`, the editions), a category type below `category` (`…/category/genre/`, the genres), and below them their values (a label, a category value). A section's listing shows each category type it browses as an entry of its own, so the extra level below `category` doesn't show in the GUI. A fixed name may follow an open one where nothing open comes after it: the items of a person keep their identity paths, so `role` can follow a person's id. Content types keep their declared ids (`movies`, `tvshows`, `x-homevideos`). `library://` paths and the local library's own paths are unaffected.

Each level has fixed names: a section or `backends` at the top, and below an instance `content`, `views`, `items` or (later) `art`. So paths parse without a registry lookup, and nothing can clash.

The instance level is called **`content/`, not `library/`**: it lists an instance's content types, browsed by Kodi's nodes. It is neither Kodi's library node structure (`library://`) nor the backend's own structure (`views/`). Its entry is still labelled "Library" in the GUI.

## Library nodes for backends

Where backends appear in Kodi's libraries is presentation, so it lives in `library://`, not in `media://`. The library node type `backends` lists the instances that serve a content type of its `group` (`video`, `audio`). Kodi ships one per library:

```xml
<!-- system/library/video/backends.xml -->
<node order="70" type="backends" group="video" inline="true">
  <label>24083</label>
  <icon>DefaultNetwork.png</icon>
</node>
```

Below an instance, the node lists the instance's content types of that group:

```
library://video/backends.xml/<provider>/<instance>/
  → media://backends/<provider>/<instance>/content/movies/
  → media://backends/<provider>/<instance>/content/tvshows/
```

- **Empty content types are hidden:** content types the instance reports having nothing of are left out, as Kodi's own nodes hide with `Library.HasContent()`. An instance that can't tell yet shows them all. The same applies to `media://…/<instance>/content/`.
- **One content type opens directly:** an instance with only one content type in that group opens it directly, without the list in between.
- **One instance:** `backend="<provider>/<instance>"` on the node pins it to one instance. Without a backend to list, the node is left out.

### Inline nodes

`inline="true"` on a library node that lists nodes (a node folder, a `backends` node) shows its nodes in the parent's listing, at the node's own position and with their own paths. With the node above, each backend instance appears next to Movies and TV shows in the video library, not inside a "Backends" folder. This is a generic node feature; nodes listing media items ignore it.

### Customised library nodes

Users with customised library nodes (a `library/video/` folder in their profile) don't get the shipped `backends` node, as for any node Kodi adds. They can add it themselves.

## Three kinds of paths

| Kind | For | Form |
|---|---|---|
| **Identity path** | every node of one backend that has an id: movie, episode, song, show, season, set, album, person | `media://backends/<provider>/<instance>/items/<type>/<id>/`, variants `…/variant/<variant-id>` |
| **Combined path** | every node with an identity **and an external id** in combined views (shows, seasons, sets, and playable items once duplicates are folded) | `media://<section>/<node>/<merge key>/…`, e.g. `media://tvshows/tvshow/tmdb:1399/1/` |
| **Browse path** | nodes without an identity: sections, node lists, facet values, structure Kodi builds itself, server views | `media://movies/category/genre/Action/`, `…/<instance>/content/movies/movie/`, `…/<instance>/views/<view-id>/` |

**One path per node and backend**, whichever listing shows it. Drilling into a show from the instance view or from a server view always goes to its identity path, which lists its seasons. A playable item's identity path is resolved at play time (see [Playback paths and special listings](playback-and-listings.md)). Ids are URL-encoded.

A collection's identity path ends in `/`, as it opens as a listing; a playable item's path doesn't.

### Example: one instance

A media server with the backend id `library.backend.mediaserver/srv-4f2a.anna`, shortened to `…/srv-4f2a.anna/` below (the full form is `media://backends/library.backend.mediaserver/srv-4f2a.anna/`):

| Node | Kind | Path |
|---|---|---|
| the instance | browse | `…/srv-4f2a.anna/` |
| its movies | browse | `…/srv-4f2a.anna/content/movies/movie/` |
| its action movies | browse | `…/srv-4f2a.anna/content/movies/category/genre/Action/` |
| the movie "First Contact" (server id `4711`) | identity | `…/srv-4f2a.anna/items/movie/4711` |
| its director's cut | identity | `…/srv-4f2a.anna/items/movie/4711/variant/4711-dc` |
| the show "Star Trek: TNG" | identity | `…/srv-4f2a.anna/items/tvshow/s88/` |
| its season 1 | identity | `…/srv-4f2a.anna/items/season/s88-1/` |
| an episode of it | identity | `…/srv-4f2a.anna/items/episode/e9001` |
| the movie's director (server id `p17`) | identity | `…/srv-4f2a.anna/items/person/p17` |
| the people credited on movies | browse | `…/srv-4f2a.anna/content/movies/person/` |
| the movies the person is credited on, any role | browse | `…/srv-4f2a.anna/content/movies/person/p17/` |
| the movie directors | browse | `…/srv-4f2a.anna/content/movies/role/director/` |
| the movies the person directed | browse | `…/srv-4f2a.anna/content/movies/person/p17/role/director/` |
| the roles people have in movies | browse | `…/srv-4f2a.anna/content/movies/role/` |
| the movie writers | browse | `…/srv-4f2a.anna/content/movies/role/writer/` |
| the movies the person wrote | browse | `…/srv-4f2a.anna/content/movies/person/p17/role/writer/` |
| a band (server id `a42`) | identity | `…/srv-4f2a.anna/items/person/a42` |
| the album artists | browse | `…/srv-4f2a.anna/content/music/role/albumartist/` |
| the albums of the band | browse | `…/srv-4f2a.anna/content/music/person/a42/role/albumartist/` |
| the composers of music | browse | `…/srv-4f2a.anna/content/music/role/composer/` |
| the editions of movies | browse | `…/srv-4f2a.anna/content/movies/variant/edition/` |
| the director's cuts | browse | `…/srv-4f2a.anna/content/movies/variant/edition/Director's Cut/` |
| what the director is credited on: movies, shows, … | browse | `…/srv-4f2a.anna/items/person/p17/` |
| the director's filmography, in any role | browse | `…/srv-4f2a.anna/items/person/p17/within/movie/` |
| the band's songs, from "All songs" | browse | `…/srv-4f2a.anna/items/person/a42/within/song/` |
| the movie's poster choices | art choices | `…/srv-4f2a.anna/items/movie/4711/artchoices/poster/` |
| a poster given relative to the server (later) | art | `…/srv-4f2a.anna/art/images/4711/poster-ab12.jpg` |

The same nodes in combined views, where several backends may have them:

| Node | Kind | Path |
|---|---|---|
| all movies of every backend | browse | `media://movies/movie/` |
| all action movies | browse | `media://movies/category/genre/Action/` |
| the show (TMDB id 655) | combined | `media://tvshows/tvshow/tmdb:655/` |
| its season 1 | combined | `media://tvshows/tvshow/tmdb:655/1/` |
| the director, merged by TMDB id 1234 | combined | `media://movies/person/tmdb:1234/role/director/` |
| the movie, before duplicates are folded (phase 6) | identity | `…/srv-4f2a.anna/items/movie/4711` |

## Combined nodes

**Combined nodes belong to Kodi, not to a backend.** They consist of members, one per backend that has the node:

- a show with season 1 on one backend and season 2 on another lists both seasons;
- the same season in the same episode order on both becomes one season node;
- the same episode (same external id) on both becomes one item with the variants and sources of both.

Combined paths are used even while only one backend has the node, so favourites and playlists survive a second backend appearing.

### What goes where for a folded item

| Action | Goes to |
|---|---|
| playback | a variant or source of any member, chosen by backend priority (local first) or by the user; Kodi asks its owner |
| play state from playback | the member played |
| explicit edits (watched, rating, title, art) | every member that supports them |
| metadata shown | the member of the highest backend priority |
| refresh and delete | the member the user picks (Kodi asks which backend) |

Locally kept state is keyed by the member's identity or variant path, never by the combined path.

### Merge key

The merge key is an external id. Backends report every external id they know. Kodi keeps an equivalence table: ids reported together belong to the same node, transitively. The table is a cache that can be rebuilt.

New paths use the group's id of the highest priority (e.g. tmdb > tvdb > imdb), but a path with any id of the group resolves, so a merge of two groups breaks nothing. Kodi asks backends with every id of the group.

### No external id, no merging

An item without an external id (home videos, …) keeps its identity path in combined views and is listed once per backend that has it.

Titles, years or names are never a merge key: they aren't unique, and a wrong merge sends play state and edits to the wrong item. Items of two backends without a shared id stay separate entries. A manual "merge with" is a possible later addition.

### External ids per media type

External ids are per media type: tmdb / tvdb / imdb for video, MusicBrainz for music, and for media types to come (games, pictures, books) whatever ids exist for them, e.g. IGDB ids or ROM hashes for games, ISBN for books. A type without such ids is never merged.

## TV shows: seasons and episode orders

### Seasons and episodes

Seasons below a combined show merge by season number within the same episode order (`media://tvshows/tvshow/tmdb:1399/1/`). The key builds on the show's external id, so it's unique. Season and episode numbers are plain integers (no padding); specials are season 0, as in Kodi and the large databases today.

**Episodes are folded only by external id**, never by number: backends can number the same episode differently.

A backend's show offers "All seasons" and is flattened (`videolibrary.flattentvshows`) as a local show is. Both list `…/items/tvshow/<id>/within/episode/`: the show's episodes, by a recursive listing request with the show as parent. Such a path exists for any node and type: `…/items/<type>/<id>/within/<type>/` lists the nodes of a type anywhere within a node, such as an artist's songs. Which listings of a backend get an "All …" item comes from one table: a row names the type of the node, the children it applies to, the type the item lists within the node and its label, such as an artist's albums getting "All albums" with the songs the person is an artist of. Backends have no pseudo-season with art of its own, so "All seasons" shows the show's art, and a flattened show with one season the art of that season.

### Episode orders

A show can have several episode orders: aired, DVD, absolute, and the alternative orders of TMDB / TVDB. An order can move episodes between seasons, so it's chosen per show, not per season.

- Every member reports the order or orders its numbers belong to (default: aired); a backend can offer several.
- Orders aren't variants: they arrange the same episodes, so play state and edits stay on one episode.
- The UI works as for versions and sets. Flattened (the default), the show lists its seasons in one order: the highest-priority member's, or the one last chosen, remembered per show. The user switches with a toggle or "sort by". Not flattened, drilling into the show lists its orders first.
- The default order has no path segment, others do: `…/tmdb:1399/dvd/1/`.
- Episodes without an external id appear only in their backend's order.
- A show with one order looks as today.

## Extras and related items

Extras have identity paths like every node with an identity, not paths below their item: `…/items/extra/<id>`, `…/items/extrafolder/<id>/`. Ownership decides where a node is listed, not how it is addressed: play state, playback and edits name an extra by its reference, and an extra a service adds to another backend's item belongs to that service, so a path below the item would mix two backends.

An item's related nodes are listings of the relation, as `within/` is:

| Listing | Path |
|---|---|
| a movie's extras (its related links of owned types) | `…/items/movie/4711/extra/` |
| only its trailers | `…/items/movie/4711/extra/trailer/` |
| its related items (links of the other types) | `…/items/movie/4711/related/` |
| only its sequels | `…/items/movie/4711/related/sequel/` |

Their answers can mix types. Once duplicates are folded, a combined item has them too (`media://movies/movie/tmdb:603/extra/`), listed from every provider with extras for that id.

## Facets and people

### Categories, tags and years

A backend's own paths name a category value by the backend's id if it has one, otherwise by its text: `…/content/movies/category/genre/<id>/`. Combined paths name it by its text, with every external id it has as an option, sorted by type: `media://movies/category/genre/Science%20Fiction/?id=imdb:…&id=tmdb:878`. A merged value has the external ids of all its members. Every backend gets the value as the parent of its listing, with its text and its external ids; it finds its own value by an external id of a type it knows, otherwise by the text. A local database, which keeps no ids of values, makes the value a rule of its own query. Nothing has to be resolved first and no other backend has to be available. A saved path keeps working whichever backends are enabled: every backend finds the value by an external id it knows, or by the text. People can be named by their merge key alone (below) because they merge only by external id, so every member has it; a merged category can have members that know only its text.

Tags (`…/tag/<text>/`) and years (`…/year/2002/`) are named and merged by their value.

Path segments are encoded, never cleaned: "AC/DC" is `AC%2FDC`, and the backend is asked for exactly "AC/DC". The `id` option is encoded the same way.

### Variant labels

The `variant` node of a section lists the types of labels its content type declares for variants, each labelled by the declaration: `…/content/movies/variant/`. A type lists the labels its variants have, merged by value across backends like other facet values: `…/content/movies/variant/edition/`, `…/content/movies/variant/release/`, `media://movies/variant/edition/`. A label lists the variants with it, each in place of its item: `…/content/movies/variant/edition/Director's Cut/`. The section table is the declaration of Kodi's own content types until it moves into `kodi.library.types`; a custom content type's nodes follow from its declaration.

### People

People are no facet values: two people can share a name, and merging them would mix their filmographies. People merge like other nodes, by external id (IMDb, TMDB, TVDB, MusicBrainz artist ids, …).

Without a shared id, two backends' people merge only if the name **and** a distinguishing property match, such as the date of birth. Otherwise each backend's person is its own entry, leading to what that backend has of them: `media://backends/<provider>/<instance>/content/movies/person/<id>/`. People never get a combined path keyed by name.

A person is a node with an identity, like a movie or a show: `media://backends/<provider>/<instance>/items/person/<id>`, with the backend's id of the person. The role isn't part of it, as it belongs to the link between person and item. Below it, what the person is credited on, in any role:

- `…/items/person/<id>/` lists the types of the items the person is credited on;
- `…/items/person/<id>/within/<type>/` lists the items of a type, such as a filmography `…/within/movie/` or an artist's songs `…/within/song/`.

What a person was in is also listed by section, with the same id:

- `…/content/<section>/person/` lists the people credited on the section's items, in any role, narrowed by a query like any listing ("Artists": a role rule `artist` or `albumartist`, as the music artists node is today); `…/person/<id>/` lists the section's items the person is credited on, in any role, and `…/person/<id>/role/<role>/` those it has that role on: the role narrows the person's items, it is no part of the person;
- `…/content/<section>/role/` lists the roles people have in a section, and `…/role/<role>/` the people in that role, each leading to its items in that role: `…/content/movies/role/director/` the directors, leading to `…/content/movies/person/<id>/role/director/`, the movies a person directed; `…/content/music/role/albumartist/` the album artists, leading to `…/content/music/person/<id>/role/albumartist/`, the albums of an artist.

Several values, such as two roles, are a query, the path's `filter`, not a path of their own.

A merged person gets a combined path keyed by the merge key, `media://movies/person/tmdb:1234/role/director/`, and is listed from each member with that member's own id.

The model and the backend interface carry external ids and the date of birth for people, whether or not a backend has them today. The local database stores neither yet and catches up later; until then its people aren't merged.

## Art paths

Art has two kinds of paths, and they never overlap: images, which are files, and art choices, which are browsed.

| Path | What it is |
|---|---|
| an absolute URL, e.g. `https://server/Items/4711/Images/Primary?tag=ab12` | an image a backend gives as a full URL |
| `media://backends/<provider>/<instance>/art/<relative path>` | an image a backend gives relative to its server (phase 6) |
| `media://backends/<provider>/<instance>/items/<type>/<id>/artchoices/<art type>/` | the choices for one art type of an item, as listed in the art dialog |
| `…/artchoices/<art type>/<folder id>/` | a folder of more choices that the backend listed there |

**Images are files.** The path of an image is its stable URL and its key in the texture cache. A path relative to the server is turned into a real URL with the instance's access description (see [Playback paths and special listings](playback-and-listings.md#artwork)).

**Choosing art is browsing.** The art choice folders are only browsed in the art dialog and are never stored as art; the images listed in them keep their own paths. The folder id is the backend's own; Kodi puts it into the path and passes it back unchanged.

## A listing is named after its node

A listing about one node carries the node's reference, and Kodi gives it the node's name and art, asked from the node's backend by reference: a show's seasons, the nodes within a node, what a person was in, and later the related items of an item, such as a movie's extras. A merged node's listing is named after its highest-priority member. A value without an identity (a genre, year, studio or tag) is named by its value.

## Going up

"Go up" from an identity path, after jumping in from a favourite or widget, leads to the instance's section.

## The local databases

The local databases appear under `media://backends/database/video/` and `media://backends/database/music/` as browse nodes and are listed like any backend. Their items keep their file and `videodb://` / `musicdb://` paths (see [The local database as a self-contained backend](local-database-backend.md#paths-during-the-transition)).

`plugin://` is only used underneath, to call Python backends and to resolve playback. It's never a browse path, so backend items aren't plugin items.

## Backends set no paths

The backend interface takes listing requests only: a backend never builds a path and never gets one. The database's own paths stay inside the database backend.
