# Paths

Kodi builds every path of backend content itself. Backends set no paths and never see one (see [Backends set no paths](#backends-set-no-paths)). This file lists the paths, explains which node gets which kind of path, and describes how nodes that several backends have are combined.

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

Below the section, a path continues with `<node>/[<id>/…]`, in combined views and per instance alike: for example `movies/movie/` or `tvshows/tvshow/<show>/<season>/`. The query of a listing is a URL option.

**A node is named after the kind it lists, as declared.** The kinds are the section's item types (`movie`, `tvshow`, `album`, `song`) and Kodi's facets (`category`, `tag`, `set`, `year`, `person`, `role`, `variant`).

- A content type's declaration lists the kinds it is browsed by, each with a label that the GUI shows for its node.
- The path segment is the declared name as it is, in the singular, because no plural rule fits every type. The segment is never shown.
- The same holds below an item: the variants of a movie are listed at `…/items/movie/<id>/variant/`. Each variant also has an identity path of its own, like any other item.

**Only names from fixed or prefixed vocabularies are nodes.** These are Kodi's item types and facets, and custom item types (`x-…`), which share one namespace that is unique across type add-ons.

Names from open vocabularies, which content types declare and which keep growing, come one level below the facet they belong to. That way a declaration can never clash with a node, not even with one Kodi adds later:

- a role comes below `role`: `…/role/director/` lists the people in that role, and `…/person/<id>/role/director/` narrows a person's items to that role;
- a type of variant label comes below `variant`: `…/variant/edition/` lists the editions;
- a category type comes below `category`: `…/category/genre/` lists the genres. This holds for Kodi's category types and custom ones alike (`x-platform` for games);
- below these come their values: a variant label, a category value.

A section's listing shows each category type it browses as an entry of its own, so the extra level below `category` doesn't show in the GUI.

A fixed name may follow an open one where nothing open comes after it. For example, `role` can follow a person's id, because the items of a person keep their identity paths.

Content types keep their declared ids (`movies`, `tvshows`, `x-homevideos`). `library://` paths and the local library's own paths aren't affected.

Each level has fixed names: a section or `backends` at the top, and below an instance `content`, `views`, `items` or (later) `art`. So paths can be parsed without looking anything up, and nothing can clash.

The instance level is called **`content/`, not `library/`**. It lists an instance's content types, browsed by Kodi's nodes. It is neither Kodi's structure of library nodes (`library://`) nor the backend's own structure (`views/`). Its entry is still labelled "Library" in the GUI.

## Library nodes for backends

Where backends appear in Kodi's libraries is a question of presentation, so it lives in `library://`, not in `media://`. The library node type `backends` lists the instances that serve a content type of its `group` (`video`, `audio`). Kodi ships one such node per library:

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

- **Empty content types are hidden.** Content types the instance reports having nothing of are left out, just as Kodi's own nodes hide themselves with `Library.HasContent()`. An instance that can't tell yet shows them all. The same applies to `media://…/<instance>/content/`.
- **One content type opens directly.** An instance with only one content type in that group opens it directly, without the list in between.
- **One instance.** `backend="<provider>/<instance>"` on the node pins it to one instance. If there is no backend to list, the node is left out.

### Inline nodes

`inline="true"` on a library node that lists nodes (a node folder, a `backends` node) shows those nodes in the parent's listing, at the node's own position and with their own paths. With the node above, each backend instance appears next to Movies and TV shows in the video library, not inside a "Backends" folder. This is a generic feature of nodes; nodes that list media items ignore it.

### Customised library nodes

Users with customised library nodes (a `library/video/` folder in their profile) don't get the shipped `backends` node, as with any node Kodi adds. They can add it themselves.

## Three kinds of paths

| Kind | For | Form |
|---|---|---|
| **Identity path** | every node of one backend that has an id: movie, episode, song, show, season, set, album, person | `media://backends/<provider>/<instance>/items/<type>/<id>/`, variants too |
| **Combined path** | every node with an identity **and an external id** in combined views (shows, seasons, sets, and playable items once duplicates are folded) | `media://<section>/<node>/<merge key>/…`, e.g. `media://tvshows/tvshow/tmdb:1399/1/` |
| **Browse path** | nodes without an identity: sections, node lists, facet values, structure Kodi builds itself, server views | `media://movies/category/genre/Action/`, `…/<instance>/content/movies/movie/`, `…/<instance>/views/<view-id>/` |

**There is one path per node and backend**, whichever listing shows the node. Opening a show from the instance view or from a server view always goes to its identity path, which lists its seasons. A playable item's identity path is resolved when playback starts (see [Playback paths and special listings](playback-and-listings.md)). Ids are URL-encoded.

A collection's identity path ends in `/`, because it opens as a listing; a playable item's path doesn't.

**A variant's identity path doesn't name its item.** A favourite, a bookmark or the progress of a variant is kept by its own path, so it keeps working when the backend splits the variant off into an item of its own, or merges an item into another as a variant, as long as the backend keeps its ids. Where Kodi needs the item, such as for its extras or its other variants, it takes it from the listing the variant came from, or from the variant's reference to its item when the backend gives one. Without either, what needs the item isn't offered for that variant.

### Example: one instance

A media server with the backend id `library.backend.mediaserver/srv-4f2a.anna`. Below, its paths are shortened to `…/srv-4f2a.anna/`; the full form is `media://backends/library.backend.mediaserver/srv-4f2a.anna/`.

| Node | Kind | Path |
|---|---|---|
| the instance | browse | `…/srv-4f2a.anna/` |
| its movies | browse | `…/srv-4f2a.anna/content/movies/movie/` |
| its action movies | browse | `…/srv-4f2a.anna/content/movies/category/genre/Action/` |
| the movie "First Contact" (server id `4711`) | identity | `…/srv-4f2a.anna/items/movie/4711` |
| its variants | browse | `…/srv-4f2a.anna/items/movie/4711/variant/` |
| its director's cut | identity | `…/srv-4f2a.anna/items/movie/4711-dc` |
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

Combined paths are used even while only one backend has the node, so favourites and playlists keep working when a second backend appears.

### What goes where for a folded item

| Action | Goes to |
|---|---|
| playback | a variant or source of any member, chosen by backend priority (local first) or by the user; Kodi asks its owner |
| progress from playback | the member played |
| explicit edits (watched, rating, title, art) | every member that supports them |
| metadata shown | the member of the highest backend priority |
| refresh and delete | the member the user picks (Kodi asks which backend) |

State that Kodi keeps locally is keyed by the member's identity path or variant path, never by the combined path.

### Merge key

The merge key is an external id. Backends report every external id they know, and Kodi keeps a table of which ids are equivalent: ids that are reported together belong to the same node, and so do ids linked through other ids. The table is a cache that can be rebuilt.

New paths use the id of the group with the highest priority (for example tmdb before tvdb before imdb). But a path with any id of the group resolves, so merging two groups breaks nothing. Kodi asks backends with every id of the group.

### No external id, no merging

An item without an external id, such as a home video, keeps its identity path in combined views, and it is listed once for each backend that has it.

Titles, years or names are never a merge key: they aren't unique, and a wrong merge sends progress and edits to the wrong item. Items of two backends without a shared id stay separate entries. A manual "merge with" is a possible later addition.

### External ids per media type

External ids depend on the media type: tmdb, tvdb and imdb for video, MusicBrainz for music, and for media types to come (games, pictures, books) whatever ids exist for them, such as IGDB ids or ROM hashes for games, or the ISBN for books. Items of a type without such ids are never merged.

## TV shows: seasons and episode orders

### Seasons and episodes

Seasons below a combined show merge by their season number, within the same episode order (`media://tvshows/tvshow/tmdb:1399/1/`). The key builds on the show's external id, so it is unique. Season and episode numbers are plain integers without padding. Specials are season 0, as in Kodi and the large databases today.

**Episodes are folded only by external id**, never by number, because backends can number the same episode differently.

A backend's show offers "All seasons", and it is flattened (`videolibrary.flattentvshows`) just like a local show. Both list `…/items/tvshow/<id>/within/episode/`: the show's episodes, asked for by a recursive listing request with the show as its parent.

- Such a path exists for any node and type: `…/items/<type>/<id>/within/<type>/` lists the nodes of a type anywhere within a node, such as the songs of an artist.
- Which listings of a backend get an "All …" item comes from one table. A row names the type of the node, the children it applies to, the type the item lists within the node, and its label. For example, the albums of an artist get "All albums", which lists the songs the person is an artist of.
- Backends have no pseudo-season with art of its own. So "All seasons" shows the show's art, and a flattened show with one season shows the art of that season.

### Episode orders

A show can have several episode orders: aired, DVD, absolute, and the alternative orders of TMDB and TVDB. An order can move episodes between seasons, so it is chosen per show, not per season.

- Every member reports the order or orders its numbers belong to (aired unless said otherwise). A backend can offer several.
- Orders aren't variants: they arrange the same episodes, so progress and edits stay on one episode.
- The GUI works as it does for versions and sets. Flattened, which is the default, the show lists its seasons in one order: the order of the member with the highest priority, or the order last chosen, remembered per show. The user switches with a toggle or with "sort by". Not flattened, opening the show lists its orders first.
- The default order has no path segment; the others do: `…/tmdb:1399/dvd/1/`.
- Episodes without an external id appear only in their backend's order.
- A show with one order looks as today.

## Extras and related items

Extras have identity paths like every node with an identity, not paths below their item: `…/items/extra/<id>`, `…/items/extrafolder/<id>/`. Ownership decides where a node is listed, not how it is addressed. Progress, playback and edits name an extra by its reference. And an extra that a service adds to an item of another backend belongs to that service, so a path below the item would mix two backends.

The related nodes of an item are listings of the relation, as `within/` is:

| Listing | Path |
|---|---|
| a movie's extras (its related links of owned types) | `…/items/movie/4711/extra/` |
| only its trailers | `…/items/movie/4711/extra/trailer/` |
| its related items (links of the other types) | `…/items/movie/4711/related/` |
| only its sequels | `…/items/movie/4711/related/sequel/` |

Their answers can mix types. Once duplicates are folded, a combined item has these listings too (`media://movies/movie/tmdb:603/extra/`), listed from every provider that has extras for that id.

## Facets and people

### Categories, tags and years

How a path names a category value depends on the view:

- **A backend's own paths** name a category value by the backend's id of it if there is one, otherwise by its text: `…/content/movies/category/genre/<id>/`.
- **Combined paths** name it by its text, with every external id it has as an option, sorted by type: `media://movies/category/genre/Science%20Fiction/?id=imdb:…&id=tmdb:878`. A merged value has the external ids of all its members.

Every backend gets the value as the parent of its listing, with its text and its external ids. It finds its own value by an external id of a type it knows, otherwise by the text. A local database keeps no ids of values, so it turns the value into a rule of its own query. Nothing has to be resolved first, and no other backend has to be available. So a saved path keeps working whichever backends are enabled.

People can be named by their merge key alone (see below), because they merge only by external id, so every member has that id. A merged category, in contrast, can have members that know only its text.

Tags (`…/tag/<text>/`) and years (`…/year/2002/`) are named and merged by their value.

Path segments are encoded, never cleaned up: "AC/DC" is `AC%2FDC`, and the backend is asked for exactly "AC/DC". The `id` option is encoded the same way.

### Variant labels

Variant labels are browsed in three levels:

- The `variant` node of a section lists the types of labels its content type declares for variants, each with the label from the declaration: `…/content/movies/variant/`.
- A type lists the labels its variants have, merged by value across backends like other facet values: `…/content/movies/variant/edition/`, `…/content/movies/variant/release/`, `media://movies/variant/edition/`.
- A label lists the variants that have it, each in place of its item: `…/content/movies/variant/edition/Director's Cut/`.

The section table is the declaration of Kodi's own content types until it moves into `kodi.library.types`. The nodes of a custom content type follow from its declaration.

### People

People aren't facet values: two people can share a name, and merging them by name would mix their filmographies. People merge like other nodes, by external id (IMDb, TMDB, TVDB, MusicBrainz artist ids, …).

Without a shared id, the people of two backends merge only if the name **and** a distinguishing property match, such as the date of birth. Otherwise each backend's person is an entry of its own, leading to what that backend has of them: `media://backends/<provider>/<instance>/content/movies/person/<id>/`. People never get a combined path keyed by name.

A person is a node with an identity, like a movie or a show: `media://backends/<provider>/<instance>/items/person/<id>`, with the backend's id of the person. The role isn't part of this path, because it belongs to the link between the person and an item. Below it is what the person is credited on, in any role:

- `…/items/person/<id>/` lists the types of the items the person is credited on;
- `…/items/person/<id>/within/<type>/` lists the items of a type, such as a filmography `…/within/movie/` or an artist's songs `…/within/song/`.

What a person was in is also listed by section, with the same id:

- `…/content/<section>/person/` lists the people credited on the section's items, in any role, narrowed by a query like any listing. "Artists" is such a listing with a role rule `artist` or `albumartist`, as the music artists node is today.
- `…/person/<id>/` lists the section's items the person is credited on, in any role, and `…/person/<id>/role/<role>/` lists those the person has that role on. The role narrows the person's items; it isn't part of the person.
- `…/content/<section>/role/` lists the roles people have in a section, and `…/role/<role>/` lists the people in that role, each leading to their items in that role. For example, `…/content/movies/role/director/` lists the directors and leads to `…/content/movies/person/<id>/role/director/`, the movies a person directed. `…/content/music/role/albumartist/` lists the album artists and leads to `…/content/music/person/<id>/role/albumartist/`, the albums of an artist.

Several values, such as two roles, are a query in the path's `filter` option, not a path of their own.

A merged person gets a combined path keyed by the merge key, `media://movies/person/tmdb:1234/role/director/`, and is listed from each member with that member's own id.

The model and the backend interface carry external ids and the date of birth for people, whether or not a backend has them today. The local database stores neither yet and catches up later. Until then, its people aren't merged.

## Art paths

Art has two kinds of paths, which never overlap: images, which are files, and art choices, which are browsed.

| Path | What it is |
|---|---|
| an absolute URL, e.g. `https://server/Items/4711/Images/Primary?tag=ab12` | an image a backend gives as a full URL |
| `media://backends/<provider>/<instance>/art/<relative path>` | an image a backend gives relative to its server (phase 6) |
| `media://backends/<provider>/<instance>/items/<type>/<id>/artchoices/<art type>/` | the choices for one art type of an item, as listed in the art dialog |
| `…/artchoices/<art type>/<folder id>/` | a folder of more choices that the backend listed there |

**Images are files.** The path of an image is its stable URL and its key in the texture cache. A path relative to the server is turned into a real URL with the instance's access description (see [Playback paths and special listings](playback-and-listings.md#artwork)).

**Choosing art is browsing.** The folders of art choices are only browsed in the art dialog, and they are never stored as art; the images listed in them keep their own paths. The folder id is the backend's own: Kodi puts it into the path and passes it back unchanged.

## A listing is named after its node

A listing about one node carries the node's reference. Kodi gives the listing the node's name and art, which it asks from the node's backend by the reference. Such listings are the seasons of a show, the nodes within a node, what a person was in, and the extras and related items of an item.

The listing of a merged node is named after its member with the highest priority. A value without an identity, such as a genre, a year, a studio or a tag, is named by its value.

## Going up

"Go up" from a path Kodi jumped to, such as from a favourite or a widget, leads to where browsing would have come from.

- **An item leads to its holder**, such as a season to its TV show. Its identity path doesn't name the holder, so the listing of the item's children tells it: the listing is named after the item and has it already.
- **An item without a holder** leads to the instance's node of its type, such as its TV shows, or to the section if it has no such node.
- **A listing below an item**, such as its variants, its extras or the episodes within a show, leads to the item when the item opens as a listing, and otherwise as the item itself does.
- **A browse path** leads up as it is built: a value to its node, a node to its section, a section to the instance's content and on to the instance, to every instance and to `media://`.

After browsing, going up follows the way the user came.

## The local databases

The local databases appear under `media://backends/database/video/` and `media://backends/database/music/` as browse nodes, and they are listed like any backend. Their items keep their file paths and their `videodb://` and `musicdb://` paths (see [The local database as a self-contained backend](local-database-backend.md#paths-during-the-transition)).

Backend items aren't plugin items. Python backends are called through `kodilibrary`, not through `plugin://` paths, and their items are resolved for playback through their `media://` identity paths.

## Backends set no paths

The backend interface takes only listing requests: a backend never builds a path and never gets one. The database's own paths stay inside the database backend.
