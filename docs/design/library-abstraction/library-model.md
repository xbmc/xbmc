# Library model: storage, model, presentation (needs discussion)

Today the local library mixes three things: how items are stored (tables), what they are (movies, versions, people, sets) and how they're shown (`videodb://` paths that mirror the tables, `CFileItem`s carrying database ids). With several backends these need to be separate:

```mermaid
flowchart LR
  subgraph S["Storage (each backend's own business)"]
    DB[(video / music database)]
    MS[(media server)]
    UP[(UPnP server)]
  end
  subgraph M["Library model (what crosses the backend boundary)"]
    N["nodes: items and collections<br/>identity, metadata, variants, sources, links"]
  end
  subgraph P["Presentation (Kodi)"]
    V["media:// tree, library nodes, combined views,<br/>version list or chooser, CFileItem, ListItem.*"]
  end
  DB --> N
  MS --> N
  UP --> N
  N --> V
  V -- "edits (one change set per item)" --> N
```

- **Storage** is each backend's business. Kodi core doesn't care whether an item is a table row, a server item or a disc.
- **The model** is what backends answer in and what edits target: nodes with identity, metadata, variants, sources and typed links.
- **Presentation** is Kodi's: paths, views, which relations are shown and how (e.g. versions as a list or a chooser, as the existing "flatten versions" setting decides). Backends don't shape it.

A node's data is a **record**: generic, not a wrapper around `CVideoInfoTag` / `CMusicInfoTag`, so new and custom types (pictures, books, games) fit without new fields:

- **common metadata** every node can have: title, sort title, original title, description (a movie's plot, an album's review, a person's biography), three dates (`began`: premiered, first aired, released, born, formed, taken; `ended`: a show's end, died, disbanded; `added`), duration, ratings by source, user rating, art;
- **type metadata**, only what one type has: a movie's certification and tagline, an album's type, a song's lyrics, a person's gender; Kodi's types have fixed fields, custom types the fields their type add-on declares;
- categories and tags, links (people with roles, related nodes, the position below the parent), holders, variants, the source, progress and hints for listings.

**Holders:** a node names the items holding it, by reference and with their titles if the backend has them: at least its direct holders, one per holder type the type structure declares (an episode its season, a season its show, a song its album), and optionally those further up (an episode also its show), which save Kodi requests. Only the backend knows an item's holders in every listing, such as "recently added" or a search. Kodi fills in what is missing by asking for the holders by their references (a season's show, a missing title), once per backend and holder type for a listing, and cached.

**Progress** is what the user did with an item, in terms that fit every type, also those that aren't played: how often they finished it (a movie watched, a song played, a book read, a picture viewed), when they last used it, and where they stand in it, as a current position and the length it was taken against, in the unit of the item's type (seconds for video and audio, pages for a book, children for a picture album read in order).

How the common metadata maps to some types:

| Field | Movie | TV show | Episode | Album | Song | Person | Picture (custom) |
|---|---|---|---|---|---|---|---|
| title | title | title | title | title | title | name | title |
| sort title | sort title | sort title | | | | sort name | |
| original title | original title | original title | original title | | | | |
| description | plot | plot | plot | review | | biography | caption |
| began | premiered | first aired | first aired | release date | | born, formed | date taken |
| ended | | ended | | | | died, disbanded | |
| added | date added | date added | date added | date added | date added | | date added |
| duration | runtime | | runtime | | duration | | |
| ratings | by source | by source | by source | by source | by source | | |
| user rating | ✓ | ✓ | ✓ | ✓ | ✓ | | ✓ |
| art | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |

The type metadata of Kodi's types, only what one type has:

| Type | Fields |
|---|---|
| movie | certification, tagline, outline, top 250 |
| tvshow | certification, status |
| season | none (its number is its position) |
| episode | the season and episode shown for specials, production code |
| musicvideo | album name, track |
| album | album type (album, single, EP, …), compilation, box set, original release date |
| song | lyrics, BPM, comment |
| person | gender, kind (person, group, orchestra, …), disambiguation, instruments |

What the tags kept as strings becomes generic: cast, directors and artists are person links, season, episode and track numbers the position, genres and studios categories, IMDb or MusicBrainz ids external ids.

**In two steps.** First the add-on APIs speak the model: a backend add-on answers in records, and its bridge builds the `CFileItem` Kodi works with, through one converter that maps the record to the info tags and the item's library properties. Inside Kodi nothing changes, and what add-on authors depend on, the Python API and later the binary one, is model-shaped from the start. Later, as the goal, records cross the backend interface and the library manager converts them, which features working on the model inside Kodi need (folding duplicates, relations through providers, generic views of custom types); add-ons don't change then. The local databases keep answering list items until the model has proven itself. A list item doesn't keep its record: it keeps its library identity (reference, source, variant data), and more data about an item is asked of the library by the reference.

## Building blocks of the model

| Building block | What it is | Suggested properties |
|---|---|---|
| **Reference** | which item, collection or person something is; part of every node | backend instance (`<provider>/<instance>`), type, id (a string, unique within the instance); external ids (IMDb, TMDB, TVDB, MusicBrainz, TMDB collection, …) |
| **Media item** | something you watch or listen to: movie, episode, music video, song, picture, … | reference; common and type metadata (above); default variant; hints for the listing (has variants, has extras, has related); progress if it has no variants |
| **Variant** | one form of a media item: an edition or a quality, the same item in another format | reference; parent reference; labels by type, as its content type declares them (movies: edition "Director's Cut – Remastered", release "Blu-ray Remux"); whether it is the default; metadata overriding the parent's (art, runtime, title suffix); stream details (which give the quality); progress (finish count, last used, current position and length); sources |
| **Source** | where a variant is played from; nothing of its own to show. Several sources of one variant are interchangeable copies (alternatives), not pieces | id; owner (the backend that resolves it); a description that comes with the listing: kind (file, disc image, disc folder, stream), ordered parts (a stack is one source with several parts), container, locator (disc playlist or title, start/end time); the URL, listed for local sources, resolved by the owner at play time for remote ones |
| **Collection** | a node that holds other nodes: set, TV show, season, album, extras folder | reference; metadata (title, plot, art); children, possibly of several types (a set with movies and series); each child's position (episode number, track number, order in a set) |
| **Category** | a typed value items carry and are browsed by: genre, studio, country, mood, platform, … | its type (declared once, see [browse model](browse-model.md#categories-and-tags)); its value (the text); optionally the backend's id, external ids and art. A category can be identified by something other than its text (an external id), even where a backend doesn't give one. Merged across backends by an external id both have, otherwise by type and text |
| **Tag** | a free label on items, usually the user's | its text, by which it is identified and merged |
| **Person** | anyone credited on items: actor, director, composer, the artist of a song or an album (a band and an orchestra too), … | reference; name; art; biography; external ids; date of birth (with the name, the merge key for people without a shared external id). Roles aren't properties of the person; they sit on the link to each item (one link per role). The local databases keep video people and music artists apart, so they are two sets of persons until merged by external id |
| **Link** | a relation between two nodes (see the next table) | the relation; the two references; what belongs to the relation itself: position (child), role (person), label and position (related: a declared related type such as sequel, soundtrack or trailer; the position orders extras) |

An **extra** isn't a building block of its own: it's a node linked to its item by a **related** link of an owned type (`trailer`, or the generic `extra`). Extras are nodes of two item types, whatever their media: `extra`, a playable extra (a trailer, a commentary, a poster scan; audio, video and pictures are told apart by the source's MIME type), and `extrafolder`, which holds extras and extras folders ("Behind the scenes", an artbook).

## Relations between nodes

| Relation | Between | Carries | Example |
|---|---|---|---|
| **child** (browse) | container → item | position (track, episode, collection order) | show → season → episode, album → song, set → movies |
| **variant** | same media type, one level | the variant node holds its labels (edition, release, …); quality follows from its streams | theatrical and director's cut of a movie, 4K and 1080p side by side, a song as FLAC and MP3 |
| **related** | any type ↔ any type | a declared related type (sequel, soundtrack, trailer, …); a position | Star Trek TNG ↔ its movies, a movie ↔ its soundtrack album; a movie → its trailers and featurettes (extras) |
| **person** | person ↔ item | role (actor, director, composer, …); one link per role | an actor who also directed the film |

Below a variant, **sources** say where it is played from: a file, a stream, a disc playlist. A backend describes the one copy it plays per item or variant; copies a user tells apart are variants, and ways to deliver one copy are playback options. Several sources of one variant come only from folding duplicates: the same content locally and on a server, or on two servers, one source per member with its owner, built by Kodi; Kodi picks one at play time, by availability or preference. The parts of a stack aren't several sources but ordered parts of one source: all of them are needed for one playback. Sources have nothing of their own to show.

```mermaid
flowchart TB
  SET["set: Star Trek Collection"]
  TNG["tvshow: Star Trek: TNG"]
  S1["season 1"]
  E1["episode 1×01"]
  FC["movie: First Contact<br/>(default variant: Theatrical)"]
  INS["movie: Insurrection"]
  V1["variant movie<br/>edition: Theatrical · 1080p"]
  V2["variant movie<br/>edition: Director's Cut – Remastered · 4K"]
  V3["variant movie<br/>edition: Director's Cut – Remastered · 1080p"]
  SRC1["source: file.mkv"]
  SRC2["source: disc.iso, playlist 00012"]
  EX["extrafolder: Behind the scenes"]
  P["person: Jonathan Frakes"]
  ALB["album: First Contact (soundtrack)"]

  SET -- child --> FC
  SET -- child --> INS
  TNG -- child --> S1 -- child --> E1
  TNG <-- related --> FC
  TNG <-- related --> INS
  FC -- variant --> V1
  FC -- variant --> V2
  FC -- variant --> V3
  V1 -. source .-> SRC1
  V2 -. source .-> SRC2
  FC -- "related: extra (owned)" --> EX
  P -- "person: actor" --> FC
  P -- "person: director" --> FC
  FC <-- "related: soundtrack" --> ALB
```

**Rules**

- **Variant or separate item?** Same identity in the external system the backend follows means variant: a director's cut or remaster of a movie has the same IMDb/TMDB id, and a remastered song keeps its MusicBrainz recording id. Different identity means a separate item, linked through **related** if at all: a live recording has its own recording id and lives on its own album. The backend decides; the model allows both.
- **Variants are regular nodes of the item's type** (a movie's variants are movies) with their own reference. They inherit what they don't override (plot, cast) and override what differs (art, runtime, streams). The **labels** belong to the variant node; quality isn't a label but follows from its stream details.
- **Variant labels by type, declared per content type.** A variant tells what Kodi can't see in its streams with labels of types its content type declares: movies, TV shows and music videos an `edition` (theatrical, director's cut, extended) and a `release` (Blu-ray rip, remux, WEB-DL, TV recording); music an `edition` (deluxe, remaster) and a `release` (CD, vinyl, web); a custom content type its own, such as games a `region` and a `revision`, or books a `format` and a `translation`. Labels are free text; a type its content type doesn't declare is left out. What differs in the streams (resolution, HDR, 3D, languages, codecs) stays with stream details, the same for every backend. Skins show the labels joined in declared order (`ListItem.VariantName`, for any type; `ListItem.HasVariants` and `ListItem.IsDefaultVariant` alike), and a label by type for custom types later (`ListItem.VariantLabel(region)`). The video labels skins use today (`ListItem.VideoVersionName`, `HasVideoVersions`, `IsDefaultVideoVersionName`) stay, and the generic ones fall back to them for the local library's versions.
- **One level:** variants have no variants; two qualities of one edition are siblings. The parent is the logical item with a default variant, as in the local database today; an item without variants needs no variant node.
- **Relations are generic, not per media type.** Movie + variant is what skins know as `videoversion`; song + variant or picture + variant (RAW + JPEG) need no new kind. Existing types such as `VIDEO_VERSION` stay as mappings at the boundary, like `ACTOR` / `DIRECTOR` / `WRITER` map to person + role.
- **Variant or source?** If the user sees and chooses it with its own metadata, it's a variant. If it's a technical detail with nothing to show (a disc playlist, the parts of a stack, the episodes of a multi-episode file), it's a source. Several episodes can share one source with different locators, e.g. one Blu-ray ISO. Copies that differ in something the user cares about (edition, quality) are variants; identical copies are sources of one variant.
- **Related types are declared** centrally, like category types, and say how Kodi treats a link. `owned`: the related node is an extra of the item, reached through the item and not listed in the library on its own; this says nothing about storage, as a service can add owned links to another backend's item. The target of an owned link is an `extra` or an `extrafolder`, and the target of any other link is not; Kodi leaves out an answer where the two don't match. `extra` is the generic owned type, for an extra nothing more specific fits.
- **A link is named from the item it is asked for.** Asked for Insurrection's related items, a provider answers First Contact as its `prequel`, whether it stores the link from that side, from the other side as a `sequel`, or not at all. How a provider stores links is its own; Kodi shows the type it is given.
- **Nested extras** come from the target, not the relation: an owned link can point to an `extrafolder`, whose children are ordinary child links and can be folders again. What is inside is reached only through the folder, which is a child of no library node.
- **Collections can be mixed and ordered.** A set holds its members as children, possibly of several types (media server collections hold movies and series), with an order on the membership link. A collection is a container; **related** is a link between peers.
- **Editing a relation** stays with the backend or service that holds it.

**Related types and extras: examples**

Related types as Kodi might declare them; the labels are strings of the declaring add-on:

```xml
<related type="sequel" label="…"/>
<related type="prequel" label="…"/>
<related type="soundtrack" label="…"/>
<related type="soundtrackof" label="…"/>
<related type="spinoff" label="…"/>
<related type="spunofffrom" label="…"/>
<related type="trailer" label="20410" owned="true"/>
<related type="extra" label="…" owned="true"/>
```

| Link | Type | Owned | Asked for the other item, a provider answers |
|---|---|---|---|
| First Contact → Insurrection | `sequel` | no | Insurrection → First Contact, `prequel` |
| First Contact → its soundtrack album | `soundtrack` | no | the album → the movie, `soundtrackof` |
| TNG → Deep Space Nine | `spinoff` | no | Deep Space Nine → TNG, `spunofffrom` |
| First Contact → its theatrical trailer | `trailer` | yes | none: an extra is reached through its item only |
| First Contact → "Behind the scenes" | `extra` | yes | none |

Extras are `extra` or `extrafolder` nodes whatever their media; the source's MIME type tells Kodi how to play them:

| Extra | Item type | Source MIME type | Kodi |
|---|---|---|---|
| a trailer | `extra` | `video/mp4` | plays it |
| a commentary or an interview | `extra` | `audio/flac` | plays it |
| a poster scan | `extra` | `image/jpeg` | shows it in the picture viewer |
| an artbook as images | `extrafolder` with an `extra` per page | `image/jpeg` | opens the folder; playing it is a slideshow |
| a game's soundtrack | `extrafolder` with an `extra` per track | `audio/…` | plays it like an album |

Nested extras, an owned link to a folder whose children are ordinary child links:

```
movie ──related (extra, owned)──────▶ "Behind the scenes" (extrafolder)
                                          ├─child─▶ "Making of" (extra)
                                          └─child─▶ "Visual effects" (extrafolder)
                                                       └─child─▶ "Space battle breakdown" (extra)
```

**Resolving relations**

The far end of a relation (variant, extra, related item, collection member, person) can be named in two ways, and whoever can resolve it answers:

| Target named by | Resolved by | Example |
|---|---|---|
| **internal reference** `{backend instance, type, id}` | the backend that owns the id | a media server linking a series to a movie by its own item id; the local database's movie ↔ TV show link; Jellyfin media sources as variants |
| **external ids** (IMDb, TMDB, TVDB, MusicBrainz, a TMDB collection id, …) | any backend, provider or service that knows items with those ids | TNG's movies found in the local library and on a server by their TMDB ids; an extras service listing trailers for a TMDB id; "the 4K copy on server B" as a variant; collection members by a TMDB collection id |

- **Providers don't have to own the node they add to.** A backend answers for its own items and can also offer its items as variants, extras or related items of another backend's node, matched by external ids. A service owns no browsable library at all and only answers relation lookups (extras, trailers, related media).
- **Kodi asks every provider that can answer for the node's type and merges the results.** Every result carries its own reference, so drilling in, playback and edits reach its owner; `ListItem.Backend*` shows where it comes from.
- **The same match by external ids folds duplicates in phase 6 (library model)**, so it's built once. A folded node belongs to Kodi and consists of members, one per backend; what goes to which member is in [Paths](paths.md#three-kinds-of-paths). Episode orders (aired, DVD, …) are no variants but alternative arrangements of the same episodes, chosen per show (same place).
- **Targets nobody can resolve** (a related movie in no library, a server that's offline) are left out, or shown as unavailable where that's useful (e.g. "missing from the collection").
- **Cost:** resolving by external ids may ask several providers, so it happens lazily (info dialog, play time) and is cached; listings carry at most a hint that relations exist.

**Loading relations lazily**

Asking several backends and services per listed item would make every listing as slow as the slowest provider. So:

- **Listings carry hints only:** "has variants", "has extras", "has related"; a related link of an owned type counts as an extra, any other as related. The local database already computes the first two per row; media servers usually send them with their listings (e.g. a media source count). Providers matching by external ids contribute no hints.
- **An item's own variants as a detail:** the item's own backend knows its variants when it gives the item, so a listing can ask for them as a detail, as for stream details or cast. Kodi asks for it where it lists every variant instead of its item (flattened listings, `videolibrary.flattenversions`), which then show only the variants of the item's own backend. Elsewhere the listing carries the hint, and the variants are asked for per item: the hybrid folder and the info dialog, through the relation request of every provider once relations exist.
- **Details are resolved on demand:** in the info dialog, at play time (version chooser), or when a skin asks about an item that has no hint. The GUI evaluates only visible items, so on-demand resolving is naturally limited to what's on screen. Infolabels are evaluated on the GUI thread, so the first answer is the hint (or "unknown", i.e. false); a background job resolves the item and refreshes it.
- **Results are cached** per item reference and dropped when the item or its backend changes.
- **For skins this means** relation flags from other providers may arrive a moment later; flags from the item's own backend are there with the listing.
- **Artwork and stream details of backend items** load for visible items first, not for the whole listing up front.
- **Progress** belongs to the variant, not to its sources (as the local database keeps play state per file and media servers per media source), so the finish count and the current position survive switching between copies; a parent's progress is derived from its variants.

The add-on APIs speak the model before the binary API (phase 7) freezes them: backends answer in model records, and edits name the item by its reference rather than by a GUI item.
